#include "sim/Observation.h"
#include "sim/Overview.h"

#include "core/Archetype.h"
#include "core/Fitting.h"
#include "core/Gunnery.h"
#include "core/Paint.h"
#include "core/Faction.h"
#include "economy/Market.h"
#include "economy/Resource.h"
#include "entities/ShipType.h"
#include "entities/Structure.h"
#include "missions/Mission.h"
#include "core/Goal.h"
#include "missions/MissionSystem.h"
#include "sim/InventoryList.h"
#include "sim/MissionList.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{

// How many surrounding objects to list. Brief is a turn's worth of awareness; Full is for
// deciding. Navigation anchors (stations and gates) are listed regardless of the cap,
// because "there is a station somewhere behind you" is exactly what an agent needs and
// exactly what a nearest-first cut would drop in a busy system.
constexpr size_t BRIEF_NEARBY = 10;
constexpr size_t FULL_NEARBY = 30;

std::string Fmt(const char* fmt, ...)
{
    char    buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}

const char* KindName(Proto::EntityKind k)
{
    switch (k)
    {
        case Proto::EntityKind::Star: return "star";
        case Proto::EntityKind::Planet: return "planet";
        case Proto::EntityKind::Station: return "station";
        case Proto::EntityKind::Field: return "field";
        case Proto::EntityKind::Gate: return "gate";
        case Proto::EntityKind::Nebula: return "nebula";
        case Proto::EntityKind::Derelict: return "derelict";
        case Proto::EntityKind::Npc: return "ship";
        case Proto::EntityKind::PlayerShip: return "pilot";
        case Proto::EntityKind::Structure: return "structure";
        case Proto::EntityKind::Unknown: break;
    }
    return "object";
}

// NpcRole as it travels in the snapshot (an int, to keep the protocol independent of the
// game's enums). Kept in the same order as NpcRole.
const char* RoleName(int role)
{
    switch (role)
    {
        case 0: return "trader";
        case 1: return "miner";
        case 2: return "police";
        case 3: return "pirate";
        case 4: return "warship";
        case 5: return "guard";
        default: return "ship";
    }
}

// Whether an NPC would shoot at us, from what the client can see: pirates always, plus any
// faction we are wanted by or standing badly with. This mirrors the server's own predicate
// rather than inventing a second one -- an agent that thinks a patrol is friendly while the
// server has it hunting is worse off than one told nothing.
bool HostileToPlayer(const Proto::EntitySnapshot& e, const Proto::PlayerView& p)
{
    if (e.kind != Proto::EntityKind::Npc)
        return false;
    if (RoleName(e.role) == std::string("pirate"))
        return true;
    // A flagged criminal is the police's to chase (#431 slice 10).
    if (p.criminalLeft > 0.0 && RoleName(e.role) == std::string("police"))
        return true;

    const size_t idx = (size_t)e.faction.Index();
    if (idx < p.bounty.size() && p.bounty[idx] > 0.0)
        return true;
    if (idx < p.reputation.size())
    {
        RepTier tier = Factions::TierOf(p.reputation[idx]);
        return tier == RepTier::Hostile || tier == RepTier::Hated;
    }
    return false;
}

struct Seen
{
    const Proto::EntitySnapshot* e = nullptr;
    float                        dist = 0.0f;
    bool                         hostile = false;
    // A ship of the convoy one of this pilot's escort jobs is with (#430).
    Obs::ConvoyPart convoy = Obs::ConvoyPart::None;
};

// One line per object: id, what it is, its name, how far, which way, and whatever detail
// that kind carries (ore for a field, destination for a gate, hull for a ship).
std::string Line(const Seen& s, const Proto::PlayerView& p,
                 const std::map<int, Proto::EntityLayout>* layout, double now)
{
    const Proto::EntitySnapshot& e = *s.e;
    const char* kind = e.kind == Proto::EntityKind::Npc ? RoleName(e.role) : KindName(e.kind);

    std::string name = e.name;
    std::string extra;
    if (layout != nullptr)
    {
        auto it = layout->find(e.id);
        if (it != layout->end())
        {
            if (name.empty())
                name = it->second.name;
            if (e.kind == Proto::EntityKind::Gate && !it->second.dest.empty())
                extra = "  to " + it->second.dest;
            else if (e.kind == Proto::EntityKind::Derelict && !it->second.looted &&
                     (it->second.reward > 0.0 || InventoryList::Total(e.holds) > 0))
                extra = "  lootable";  // a searched wreck says so once it is (#38)
            else if (e.kind == Proto::EntityKind::Structure)
            {
                // Whose, and how far along -- from the clock, as the client draws it (#39).
                const Proto::EntityLayout& l = it->second;
                const double               span = l.completesAt - l.startedAt;
                if (l.completesAt > now && span > 0.0)
                    extra = Fmt("  site %d%%, %.0fs left",
                                (int)((now - l.startedAt) / span * 100.0), l.completesAt - now);
                if (!l.owner.empty())
                    extra += "  by " + l.owner;
                // Whom it fires at, when that is not only back (#340).
                if (!l.defence.IsDefault())
                {
                    extra += std::string("  fires: ") + EngageName(l.defence.engage);
                    if (l.defence.engage == Engage::Enemies)
                        extra += Fmt(" below %.0f", l.defence.threshold);
                    else if (l.defence.engage == Engage::Strangers &&
                             !AllowListText(l.defence).empty())
                        extra += " but " + AllowListText(l.defence);
                }
                // Whether it stands by the holder's leave (#431 slice 6).
                if (l.licence == (int)LicenceState::Licensed)
                    extra += Fmt("  licensed %.0fh", (l.licenceUntil - now) / 3600.0);
                else if (l.licence == (int)LicenceState::Unpaid)
                    extra +=
                        Fmt("  licence UNPAID, lapses in %.0fh", (l.licenceUntil - now) / 3600.0);
                else if (l.licence == (int)LicenceState::Trespass)
                    extra += "  TRESPASSING (lawless to shoot)";
                // Its hull once it has been hit, by the rule the server destroys it by, and
                // what it mends (#431 D1): fire below that rate does nothing to it.
                Structure probe(l.pos, l.size, l.name, l.archetype);
                probe.StartBuilding(l.startedAt, l.completesAt);
                probe.SetBlueprint(l.blueprint);
                probe.SetGrewFrom(l.grewFrom);
                probe.SetDamage(l.damage, l.damagedAt);
                probe.SetMends(l.mends, l.damagedAt);
                if (probe.GetDamage(now) > 0.0f)
                    extra += Fmt("  hull %.0f%%", probe.HullFraction(now) * 100.0f);
                if (probe.MendRate() > 0.0f)
                    extra += Fmt("  mends %.0f/s", probe.MendRate());
                else if (!l.mends)
                    extra += "  unsupplied, not mending";
            }
        }
    }
    if (e.kind == Proto::EntityKind::Field && e.ore >= 0)
    {
        extra = "  " + ResourceName(ResourceType::FromIndex(e.ore));
        // A field the world's events made (#617): where it is in its life. An omen has nothing
        // to mine yet; it is a body falling in, and the moment comes when it arrives.
        if (e.phase == "arriving")
            extra += e.arrivesIn > 0.0
                         ? "  incoming: arrives in " + Overview::ArrivesIn(e.arrivesIn) +
                               ", nothing to mine until then"
                         : std::string("  incoming: nothing to mine until it arrives");
        else if (!e.phase.empty())
            extra += "  " + (e.stage.empty() ? e.phase : e.stage);
        if (e.oreMax > 0 &&
            e.phase != "arriving")  // what is left of it (#348), and of what it can hold now (#617)
            extra += Fmt(" %d left (cap %d)",
                         e.oreCap >= 0 ? std::min(e.oreLeft, e.oreCap) : e.oreLeft, e.oreMax);
        // A field with a life says when it is gone.
        if (layout != nullptr)
        {
            auto it = layout->find(e.id);
            if (it != layout->end() && it->second.expiresAt > now)
                extra += Fmt("  disperses in %.1f h", (it->second.expiresAt - now) / 3600.0);
        }
    }
    // What a wreck or a can holds (#343, #472).
    if (e.kind == Proto::EntityKind::Derelict && InventoryList::Total(e.holds) > 0)
        extra += "  holds " + InventoryList::Describe(e.holds);
    // Dockable is a component, asked of the archetype the layout names (#195) -- the same
    // question the server's docking pass asks (#34), so a dock a player builds (#44) is one
    // here too. Without a layout to ask, a station is assumed to be one, as it always was.
    bool dockable = e.kind == Proto::EntityKind::Station;
    if (layout != nullptr)
    {
        auto it = layout->find(e.id);
        if (it != layout->end() && !it->second.archetype.empty())
        {
            const Archetype* a = Archetypes::Find(it->second.archetype);
            dockable = a != nullptr && a->components.Has(Component::Dockable);
        }
    }
    if (dockable)
        extra = e.id == p.dockedStationId ? "  DOCKED HERE" : "  dockable";
    if (e.kind == Proto::EntityKind::Npc)
    {
        // No "HOSTILE" suffix: the section heading above already says it, and every
        // repeated word is a token an agent pays for.
        extra = Fmt("  %s  hull %d%%", FactionName(e.faction).c_str(), (int)(e.hullFrac * 100.0f));
        // A hauler's hold (#343): what a wreck of it would hold.
        if (e.cargo >= 0 && e.cargo < Goods::Count() && e.cargoAmount > 0)
            extra += Fmt("  carrying %d ", e.cargoAmount) +
                     ResourceName(ResourceType::FromIndex(e.cargo));
        // The convoy this pilot is paid to escort (#430): whom to fly with.
        if (s.convoy == Obs::ConvoyPart::Hauler)
            extra += "  YOUR CONVOY'S HAULER";
        else if (s.convoy == Obs::ConvoyPart::Escort)
            extra += "  your convoy's escort";
    }
    // How the pilot's guns would do against a ship, and why (#619 slice 2): the angular velocity
    // it crosses their aim at, and the quality of a shot now -- the same hit rule the server
    // applies, from this snapshot, so an estimate.
    if (e.kind == Proto::EntityKind::Npc || e.kind == Proto::EntityKind::PlayerShip)
    {
        ShipStats mine;
        for (size_t i = 0; i < p.ownedShips.size() && i < p.shipDesigns.size(); i++)
            if (p.ownedShips[i] == p.shipIndex)
                StatsOfDesign(p.shipDesigns[i], mine);
        const float omega = Obs::AngularVelocityOf(p, e);
        extra += Fmt("  omega %.2f", omega);
        if (!mine.guns.empty())
        {
            const auto aim = Obs::EstimateVolley(mine.guns, s.dist, omega, e.size);
            extra += "  hit " + aim.percent;
            if (aim.trackingLimited)
                extra += " (tracking)";
        }
    }
    // The lock between this ship and the pilot (#619), whichever way it points.
    std::string lockTag;
    for (const Proto::LockView& l : p.locks)
        if (l.id == e.id)
            lockTag += l.held ? (l.active ? "  LOCKED(active)" : "  LOCKED")
                              : Fmt("  locking %d%%", (int)(l.progress * 100.0f));
    for (const Proto::LockedByView& l : p.lockedBy)
        if (l.id == e.id)
            lockTag += l.held ? "  LOCKED ON YOU" : "  locking you";
    if (e.kind == Proto::EntityKind::PlayerShip)
    {
        // Another player (#4). Worth saying plainly: an agent that reads "pilot" as
        // scenery is one that does not know it is sharing the system with someone who
        // decides things for themselves.
        if (name.empty())
            name = "another pilot";
        extra = Fmt("  player  shield %d%%  hull %d%%", (int)(e.shieldFrac * 100.0f),
                    (int)(e.hullFrac * 100.0f)) +
                extra;  // ...and how the pilot's guns would do against it (#619 slice 2)
        // What the law says of them (#431 slice 10): a criminal is free to shoot.
        if (e.criminal)
            extra += "  CRIMINAL";
        if (e.securityStatus != 0.0f)
            extra += Fmt("  status %+.1f", e.securityStatus);
    }

    extra += lockTag;

    // An NPC ship by its design, which says how it is fitted (#464 slice 7).
    if (name.empty() && e.kind == Proto::EntityKind::Npc && !e.design.empty())
        if (const Ships::Design* d = Archetypes::FindDesign(e.design); d != nullptr)
            name = d->name;

    std::string line =
        Fmt("  #%-4d %-8s %-22s %7.0fu %-2s%s", e.id, kind, name.c_str(), s.dist,
            Obs::Compass(e.pos.x - p.pos.x, e.pos.y - p.pos.y).c_str(), extra.c_str());
    while (!line.empty() && line.back() == ' ')  // column padding, not content
        line.pop_back();
    return line;
}

// A station by id, named if this system's layout knows it. Missions address stations by id
// and survive a jump, so the station may well be somewhere else -- say so rather than
// print a bare number that looks like an id observe would list.
std::string StationName(const Obs::View& view, int id)
{
    auto named = [&](const std::string& name)
    { return view.forPlayer ? name : Fmt("%s (#%d)", name.c_str(), id); };
    if (view.layout != nullptr)
    {
        auto it = view.layout->find(id);
        if (it != view.layout->end() && !it->second.name.empty())
            return named(it->second.name);
    }
    if (view.snapshot != nullptr)
        for (const Proto::EntitySnapshot& e : view.snapshot->entities)
            if (e.id == id && !e.name.empty())
                return named(e.name);
    return view.forPlayer ? std::string("a station in another system")
                          : Fmt("station #%d, not in this system", id);
}

// " (system w-1-1)" and " (#12)" after a name, for an agent, whose tools take them; nothing
// for a player (View::forPlayer).
std::string SystemTag(const Obs::View& view, const std::string& id)
{
    return view.forPlayer || id.empty() ? std::string() : " (system " + id + ")";
}
std::string EntityTag(const Obs::View& view, int id)
{
    return view.forPlayer ? std::string() : Fmt(" (#%d)", id);
}

const char* MissionKind(int type)
{
    switch ((MissionType)type)
    {
        case MissionType::Bounty: return "bounty";
        case MissionType::Mining: return "mining";
        case MissionType::Delivery: return "delivery";
        case MissionType::Supply: return "supply";
        case MissionType::Escort: return "escort";
        case MissionType::Siege: return "siege";
        case MissionType::Contract: return "contract";
        case MissionType::Besiege: return "besiege";
        case MissionType::Survey: return "survey";
        case MissionType::Raid: return "raid";
    }
    return "job";
}

// A supply job's site, by name when the server gave one (#429).
std::string SiteName(const Proto::MissionView& m)
{
    return m.siteName.empty() ? std::string("the site") : "the " + m.siteName;
}

// Where a mission is handed in. A delivery ends at its destination; a plan's job anywhere
// (#345), so at no station; everything else goes back to the station that gave it -- the same
// rule as Simulation::MissionCompletableNow.
int HandInStation(const Proto::MissionView& m)
{
    if (IsPlanJob((MissionType)m.type))
        return 0;
    const MissionType t = (MissionType)m.type;
    return t == MissionType::Delivery || t == MissionType::Contract ? m.destStationId
                                                                    : m.giverStationId;
}

std::string MissionLine(const Obs::View& view, size_t index, const Proto::MissionView& m)
{
    std::string out = Fmt("  [%d] %s: %s -- %s\n", (int)index, MissionKind(m.type), m.title.c_str(),
                          m.description.c_str());
    if (IsPlanJob((MissionType)m.type))
    {
        // A plan's job: where it is, how long it has, and that the faction pays by wire.
        // A supply job is not handed in anywhere: it is delivered at its site (#429).
        const std::string due = Obs::JobDue(view, m);
        const std::string where =
            (MissionType)m.type == MissionType::Supply
                ? "delivered at " + SiteName(m) + " or docked at any station in its system"
                : std::string("hand in anywhere");
        out += Fmt("       reward %.0f cr, %s standing %+.1f; in %s (system %s)%s%s; %s\n",
                   m.rewardMoney, FactionName(m.faction).c_str(), m.rewardRep, m.systemName.c_str(),
                   m.systemId.c_str(), due.empty() ? "" : ", ", due.c_str(), where.c_str());
        // An escort's convoy as it is now (#430): the description is as it was when posted.
        const std::string convoy = Obs::ConvoyStatus(m, "->");
        if (!convoy.empty())
            out +=
                Fmt("       convoy: %s (system %s)%s%s\n", convoy.c_str(), m.convoySystemId.c_str(),
                    m.haulerId != 0 ? Fmt("; hauler #%d", m.haulerId).c_str() : "",
                    m.rode ? "; you have been with it" : "; you have not been with it yet");
        // A siege has two sides, and a job is for one of them (#407).
        if (IsSiegeJob((MissionType)m.type))
            out += Fmt("       for %s (%s), against %s\n", FactionName(m.faction).c_str(),
                       (MissionType)m.type == MissionType::Siege ? "besieged" : "besieging",
                       FactionName(m.against).c_str());
        return out;
    }
    if ((MissionType)m.type == MissionType::Contract)
    {
        // A market's contract (#343): where, by when, and the station it is handed in at.
        const std::string due = Obs::JobDue(view, m);
        out += Fmt("       reward %.0f cr, %s standing %+.1f; in %s (system %s)%s%s; hand in "
                   "docked at %s\n",
                   m.rewardMoney, FactionName(m.faction).c_str(), m.rewardRep, m.systemName.c_str(),
                   m.systemId.c_str(), due.empty() ? "" : ", ", due.c_str(),
                   StationName(view, m.destStationId).c_str());
        return out;
    }
    out += Fmt("       reward %.0f cr, %s standing %+.1f; hand in at %s\n", m.rewardMoney,
               FactionName(m.faction).c_str(), m.rewardRep,
               StationName(view, HandInStation(m)).c_str());
    if ((MissionType)m.type == MissionType::Delivery && m.targetCount > 0)
        out += Fmt("       you will carry %d %s (loaded into your hold when you take it; it "
                   "cannot be sold or moved, and the job fails if it is gone)\n",
                   m.targetCount, ResourceName(ResourceType::FromIndex(m.resource)).c_str());
    if (m.marketValue > 0.0)
        out += Fmt("       market value %.0f cr (what the goods sell for there); reward %.0f cr\n",
                   m.marketValue, m.rewardMoney);
    return out;
}

}  // namespace

namespace Obs
{
float AngularVelocityOf(const Proto::PlayerView& pilot, const Proto::EntitySnapshot& target)
{
    return Ships::AngularVelocity(target.pos.x - pilot.pos.x, target.pos.y - pilot.pos.y,
                                  target.vel.x - pilot.vel.x, target.vel.y - pilot.vel.y);
}

VolleyEstimate EstimateVolley(const std::vector<Ships::Gun>& guns, float distance, float omega,
                              float signature)
{
    VolleyEstimate aim;
    aim.quality = Ships::Gunnery(guns, distance, omega, signature).quality;
    aim.percent = aim.quality > 0.0f && aim.quality < 0.01f
                      ? "<1%"
                      : Fmt("%d%%", (int)std::lround(aim.quality * 100.0f));
    // At low quality, compare with the same shot without angular motion. A gun beyond
    // reach stays at zero in both cases, even on a fast crossing.
    if (aim.quality <= 0.33f && omega > 0.0f)
    {
        const float still = Ships::Gunnery(guns, distance, 0.0f, signature).quality;
        aim.trackingLimited = aim.quality < 0.5f * still;
        // A weighted mean is useful for drawing range rings, but can leave a
        // short-range gun entirely out of reach when the pilot accepts Hold.
        if (aim.trackingLimited)
        {
            aim.holdRange = std::numeric_limits<float>::max();
            for (const Ships::Gun& gun : guns)
                if (gun.damage > 0.0f)
                    aim.holdRange = std::min(aim.holdRange, gun.spec.optimal);
        }
    }
    return aim;
}

std::string ModuleName(const std::string& id)
{
    if (id == "base.gun")
        return "Base gun";
    ResourceType good;
    if (ModuleGood(id, good))
        return Goods::Def(good).name;
    return id;
}

FactionId DockedFaction(const View& view)
{
    if (view.snapshot == nullptr || view.layout == nullptr || !view.snapshot->player.docked)
        return Factions::Unaffiliated();
    auto it = view.layout->find(view.snapshot->player.dockedStationId);
    return it == view.layout->end() ? Factions::Unaffiliated() : it->second.faction;
}

const Ships::Design* CurrentHull(const View& view)
{
    if (view.snapshot == nullptr)
        return nullptr;
    const int                    i = ShipHull(view.snapshot->player.shipIndex);  // a ship's key
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (i < 0 || i >= (int)catalog.size())
        return nullptr;
    return Archetypes::ShipCatalogue().FindDesign(catalog[i].stats.design);
}

const Ships::Design* CurrentDesign(const View& view)
{
    if (view.snapshot == nullptr)
        return nullptr;
    const Proto::PlayerView& p = view.snapshot->player;
    for (size_t i = 0; i < p.ownedShips.size() && i < p.shipDesigns.size(); i++)
        if (p.ownedShips[i] == p.shipIndex)
            if (const Ships::Design* d = Archetypes::FindDesign(p.shipDesigns[i]))
                return d;
    return CurrentHull(view);
}

bool AtShipyard(const View& view, float* markup)
{
    if (view.snapshot == nullptr || view.layout == nullptr || !view.snapshot->player.docked)
        return false;
    auto it = view.layout->find(view.snapshot->player.dockedStationId);
    if (it == view.layout->end())
        return false;
    const Archetype* a = Archetypes::Find(it->second.archetype);
    if (a == nullptr || !a->Has(Component::Shipyard))
        return false;
    if (markup != nullptr)
        *markup = a->refitMarkup;
    return true;
}

namespace
{
// One module as a good here (#472 slice 10): how many the pilot has in the hold and the hangar
// and what this market asks and holds. `known` is false for a part with no good.
struct ModuleStock
{
    bool   known = false;
    int    hangar = 0, hold = 0, shelf = 0;
    double ask = 0.0;
};
ModuleStock StockOf(const View& view, const Ships::ModulePart& m)
{
    ModuleStock  out;
    ResourceType g;
    if (!ModuleGood(m.id, g))
        return out;
    const Proto::Snapshot&   snap = *view.snapshot;
    const Proto::PlayerView& p = snap.player;
    const std::vector<int>&  hangar = p.hangar.capacity > 0 ? p.hangar.goods : p.storedByType;
    auto                     at = [&](const std::vector<int>& v)
    { return g.Index() < (int)v.size() ? v[(size_t)g.Index()] : 0; };
    out.known = true;
    out.hangar = at(hangar);
    out.hold = at(p.cargoByType);
    out.shelf = at(snap.marketStock);
    out.ask = g.Index() < (int)snap.marketAsk.size() ? snap.marketAsk[(size_t)g.Index()] : 0.0;
    return out;
}

std::string Provides(const Ships::Provides& p)
{
    std::string out;
    auto        add = [&](const char* what, float v)
    {
        if (v != 0.0f)
            out += Fmt("%s%s %g", out.empty() ? "" : ", ", what, (double)v);
    };
    add("thrust", p.thrust);
    add("rcs", p.rcs);
    add("cargo", p.cargo);
    add("mining", p.mining);
    add("hull", p.hull);
    add("damage", p.damage);
    add("capacitor", p.energy);  // (#619 slice 4)
    add("recharge", p.recharge);
    add("shield", p.shield);
    add("shield refill", p.shieldRegen);
    return out.empty() ? std::string("nothing") : out;
}
}  // namespace

FitQuote QuoteFit(const View& view, const std::vector<Ships::FitLine>& fit)
{
    FitQuote             q;
    const Ships::Design* hull = CurrentHull(view);
    const Ships::Design* now = CurrentDesign(view);
    if (hull == nullptr || now == nullptr)
    {
        q.problem = "no world state yet";
        return q;
    }
    q.hull = hull->name;
    std::string why;
    PlayerStats(*now, q.before, why);
    q.after = q.before;
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    if (!Ships::PlayerFit(ships, *hull, fit, q.design, q.problem))
        return q;
    // The server refuses a design it cannot derive numbers for, as a fit it cannot make.
    if (!PlayerStats(q.design, q.after, q.problem))
    {
        q.design = Ships::Design();
        q.after = q.before;
        return q;
    }
    q.changed = q.design.id != now->id;
    float      markup = 1.5f;
    const bool yard = AtShipyard(view, &markup);
    // Modules are goods (#472 slice 10): what the fit adds comes from the hangar here, then
    // the hold, then this market's shelf; what it takes out goes to the hangar, else the hold.
    // The market's part is priced as the server prices it: the same curve, a unit at a time
    // (Market::QuoteBuyOn, from the shelf and the target the snapshot carries), at the
    // pilot's standing here, and the fee on top.
    const Proto::PlayerView& p = view.snapshot->player;
    // A station that thinks badly of a pilot charges more (the server's rule).
    const FactionId seller = DockedFaction(view);
    const float     rep =
        (size_t)seller.Index() < p.reputation.size() ? p.reputation[(size_t)seller.Index()] : 0.0f;
    const double standing = 1.0 / std::min(1.0f, SellPriceMultiplier(Factions::TierOf(rep)));
    const Ships::ModuleMoves moves = Ships::RefitMoves(*hull, *now, q.design);
    const std::vector<int>&  hangar = p.hangar.capacity > 0 ? p.hangar.goods : p.storedByType;
    auto                     at = [](const std::vector<int>& v, int i)
    { return i >= 0 && i < (int)v.size() ? v[(size_t)i] : 0; };
    for (const auto& [id, n] : moves.take)
    {
        ResourceType g;
        if (!ModuleGood(id, g))
            continue;
        const int   have = at(hangar, g.Index()) + at(p.cargoByType, g.Index());
        const int   buy = std::max(0, n - have);
        const int   shelf = at(view.snapshot->marketStock, g.Index());
        const int   target = at(view.snapshot->marketTarget, g.Index());
        const float ask = g.Index() < (int)view.snapshot->marketAsk.size()
                              ? view.snapshot->marketAsk[(size_t)g.Index()]
                              : 0.0f;
        q.fromHere += n - buy;
        q.toBuy += buy;
        // (A server that did not send the target is priced at the ask a unit, as before.)
        q.price += target > 0
                       ? Goods::QuoteBuyOn(Goods::Def(g).price, target, shelf, buy) * standing
                       : buy * ask;
        if (buy > shelf && q.problem.empty())
            q.problem = Fmt("%d more %s needed: you have %d and this market has %d", buy - shelf,
                            ResourceName(g).c_str(), have, shelf);
    }
    q.price *= 1.0 + Goods::Rules().fee;
    if (!q.changed)
        q.problem = "that is the fit the " + q.hull + " has";
    else if (!yard)
        q.problem = "refits are done docked at a station with a shipyard";
    else if (q.problem.empty() && q.after.cargoCapacity < p.cargoUsed)
        q.problem = Fmt("the hold would take %d and carries %d; sell some first",
                        q.after.cargoCapacity, p.cargoUsed);
    else if (q.price > 0.0 && q.price > p.money && q.problem.empty())
        q.problem = Fmt("the modules it needs cost %.0f cr and you have %.0f cr", q.price, p.money);
    q.ok = q.problem.empty();
    return q;
}

std::string DescribeQuote(const FitQuote& q)
{
    std::string out = q.hull.empty() ? std::string("REFIT\n") : "REFIT of the " + q.hull + "\n";
    auto        row = [&](const char* what, float a, float b, const char* fmt)
    {
        out += Fmt("  %-8s ", what) + Fmt(fmt, (double)a) + " -> " + Fmt(fmt, (double)b) +
               (a == b  ? ""
                : b > a ? "  (+)"
                        : "  (-)") +
               "\n";
    };
    row("speed", q.before.maxSpeed, q.after.maxSpeed, "%.0f");
    row("turn", q.before.turnSpeed, q.after.turnSpeed, "%.2f");
    row("cargo", (float)q.before.cargoCapacity, (float)q.after.cargoCapacity, "%.0f");
    row("mining", q.before.miningRate, q.after.miningRate, "%.1f");
    row("scanner", 1.0f + q.before.scan, 1.0f + q.after.scan, "%.1f");
    row("armour", q.before.armour, q.after.armour, "%.0f");
    row("hull", q.before.hull, q.after.hull, "%.0f");
    row("guns", q.before.damage, q.after.damage, "%.0f");
    // What the guns keep up (#619 slice 4): the burst is every gun while the capacitor lasts.
    row("burst dps", q.before.damage / Ships::PLAYER_FIRE_INTERVAL,
        q.after.damage / Ships::PLAYER_FIRE_INTERVAL, "%.0f");
    row("sustained dps", q.before.sustained / Ships::PLAYER_FIRE_INTERVAL,
        q.after.sustained / Ships::PLAYER_FIRE_INTERVAL, "%.0f");
    row("capacitor", q.before.energy, q.after.energy, "%.0f");
    row("recharge", q.before.recharge, q.after.recharge, "%.0f");
    row("shield", q.before.shield, q.after.shield, "%.0f");
    if (const float draw = Ships::EnergyDraw(q.after.modules); draw > q.after.recharge)
        out += Fmt("  warning  the guns draw %.0f energy a second flat out and the ship refills "
                   "%.0f: they empty the capacitor in about %.0f s, then fire at %.0f%%\n",
                   draw, q.after.recharge, q.after.energy / (draw - q.after.recharge),
                   100.0f * q.after.recharge / draw);
    // What the guns are made of (#464, slice 8): lasers' energy is better against shields,
    // railguns' kinetic against armour, and nothing is useless anywhere.
    const std::vector<std::string>& types = Archetypes::ShipCatalogue().damageTypes;
    std::string                     makeup;
    for (size_t t = 0; t < types.size() && t < q.after.mix.size(); ++t)
        if (q.after.mix[t] > 0.005f)
            makeup +=
                (makeup.empty() ? "" : ", ") + types[t] + Fmt(" %.0f%%", q.after.mix[t] * 100.0f);
    if (!makeup.empty())
        out += "  damage   " + makeup + " (the base gun is untyped)\n";
    if (!q.design.id.empty())
        out += Fmt("  modules  %d from your hangar and hold, %d to buy here for about %.0f cr\n",
                   q.fromHere, q.toBuy, q.price);
    out += q.ok ? std::string("  the server would take it: call refit with this fit\n")
                : "  refused: " + q.problem + "\n";
    return out;
}

std::string DescribeFitting(const View& view)
{
    const Ships::Design* hull = CurrentHull(view);
    const Ships::Design* now = CurrentDesign(view);
    if (hull == nullptr || now == nullptr)
        return "No world state yet.\n";
    const bool  yard = AtShipyard(view, nullptr);
    std::string out =
        Fmt("FITTING of your %s%s -- %s\n", hull->name.c_str(),
            now->id == hull->id ? "" : " (refitted)",
            yard ? "docked at a shipyard" : "refits are done docked at a station with a shipyard");
    out += "Fit now (pass a whole fit like this to preview_fit and refit; a fit sets no scale):\n";
    for (const Ships::FitLine& l : Ships::Normalized(now->fit))
        out += Fmt("  {\"module\": \"%s\", \"in\": \"%s\", \"on\": \"%s\", \"count\": %d}\n",
                   l.module.c_str(), l.in.c_str(), l.on.c_str(), l.count);
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    out += "Sockets (in/on: used/capacity -- modules that go there):\n";
    for (const Ships::SocketGroup& g : Ships::Sockets(ships, *hull, now->fit))
    {
        std::string mods;
        for (const std::string& m : g.modules)
            mods += (mods.empty() ? "" : ", ") + m;
        out += Fmt("  %s/%s: %d/%d -- %s\n", g.in.c_str(), g.on.c_str(), g.used, g.capacity,
                   mods.empty() ? "nothing" : mods.c_str());
    }
    out += "Modules are goods: a fit uses what you hold in the hangar here, then the hold, then "
           "buys at this market (mass; what it adds; yours in hangar/hold; on this market's "
           "shelf at its ask). Modules taken out go to the hangar, then the hold.\n";
    for (const Ships::ModulePart& m : ships.modules)
    {
        const ModuleStock k = StockOf(view, m);
        // What it costs to run, where it does: energy a cycle, and the good a gun fires (#619 s4).
        std::string runs;
        if (m.energy > 0.0f)
            runs += Fmt(" [%g energy a shot]", (double)m.energy);
        if (!m.ammo.empty())
            runs += Fmt(" [fires %s from the hold, %d shots a unit]", m.ammo.c_str(), m.rounds);
        out += Fmt("  %-16s mass %g; %s%s; you have %d/%d; market %d at %.0f cr\n", m.id.c_str(),
                   (double)m.mass, Provides(m.provides).c_str(), runs.c_str(), k.hangar, k.hold,
                   k.shelf, k.ask);
    }
    out += "Side and edge sockets take modules in pairs; drives go in the stern; a ship keeps a "
           "drive.\n";
    return out;
}

std::vector<SavedDesignRow> SavedDesigns(const View& view)
{
    std::vector<SavedDesignRow> out;
    if (view.snapshot == nullptr)
        return out;
    const Ships::Design*         now = CurrentDesign(view);
    const std::vector<ShipType>& catalog = GetShipCatalog();
    for (const Proto::SavedDesign& e : view.snapshot->player.library)
    {
        SavedDesignRow r;
        r.name = e.name;
        r.id = e.design;
        r.hullIndex = HullOf(e.design);
        const Ships::Design* d = Archetypes::FindDesign(e.design);
        std::string          why;
        r.known = d != nullptr && r.hullIndex >= 0 && r.hullIndex < (int)catalog.size() &&
                  PlayerStats(*d, r.stats, why);
        if (r.known)
        {
            r.hull = catalog[(size_t)r.hullIndex].name;
            r.thisHull = r.hullIndex == ShipHull(view.snapshot->player.shipIndex);
            r.flown = r.thisHull && now != nullptr && now->id == e.design;
            if (r.thisHull)
                r.quote = QuoteFit(view, Ships::PlayerLines(*d));
        }
        out.push_back(std::move(r));
    }
    return out;
}

namespace
{
const char* const PATTERN_NAMES[] = { "", "bands", "spine", "chevrons" };
const char* const LIGHT_NAMES[] = { "cold", "white", "warm", "amber" };

std::string HexOf(Paint::Rgb c)
{
    return Fmt("#%02x%02x%02x", c[0], c[1], c[2]);
}

int IndexOfName(const char* const* names, int first, int last, const std::string& word)
{
    for (int i = first; i <= last; i++)
        if (word == names[i] || word == std::to_string(i))
            return i;
    return -1;
}
}  // namespace

std::string DescribeLivery(const std::string& spec)
{
    if (spec.empty())
        return "plain";
    std::string  palette;
    bool         painted = false;
    Paint::Paint p;
    if (!Paint::Split(spec, palette, painted, p))
        return "unreadable (" + spec + ")";
    if (!painted)
        return palette;
    p = Paint::Snap(p);
    return palette + ", painted: hull " + HexOf(Paint::RgbOf(Paint::Role::Base, p.base)) +
           ", band " + HexOf(Paint::RgbOf(Paint::Role::Band, p.band)) + ", stripes " +
           PATTERN_NAMES[p.pattern] + ", windows " + LIGHT_NAMES[p.light];
}

std::string LiveryRules()
{
    return "Paint is looks only. Colours are snapped to a curated grid: the hull tint is a quiet "
           "metal tone (never loud), the band is bolder but must differ from the hull in "
           "lightness (it is moved if it does not), and the stripes are never flat -- bands, "
           "spine or chevrons. Windows: cold, white, warm or amber.";
}

std::string LiverySpec(const std::string& palette, const std::string& hull, const std::string& band,
                       const std::string& pattern, const std::string& light,
                       const std::string& current, std::string& why)
{
    why.clear();
    if (hull.empty() && band.empty() && pattern.empty() && light.empty())
        return palette;
    if (hull.empty() != band.empty())
    {
        why = "give both hull and band as rrggbb, or neither";
        return std::string();
    }
    if (hull.empty())
    {
        why = "pattern and light go with a hull and a band";
        return std::string();
    }
    auto read = [&](const std::string& text, Paint::Role role, Paint::Cell& out)
    {
        const std::string h = !text.empty() && text[0] == '#' ? text.substr(1) : text;
        if (h.size() != 6)
            return false;
        Paint::Rgb rgb{};
        for (int i = 0; i < 3; i++)
        {
            char*             end = nullptr;
            const std::string pair = h.substr(2 * i, 2);
            const long        v = std::strtol(pair.c_str(), &end, 16);
            if (end == nullptr || *end != '\0' || pair.find_first_of("+- ") != std::string::npos)
                return false;
            rgb[i] = (unsigned char)v;
        }
        out = Paint::Nearest(role, rgb);
        return true;
    };
    Paint::Paint p;
    std::string  curPalette;
    bool         curPainted = false;
    Paint::Paint cur;
    if (Paint::Split(current, curPalette, curPainted, cur) && curPainted)
    {
        p.pattern = cur.pattern;
        p.light = cur.light;
    }
    if (!read(hull, Paint::Role::Base, p.base) || !read(band, Paint::Role::Band, p.band))
    {
        why = "hull and band are six hex digits each, like c8b89a";
        return std::string();
    }
    if (!pattern.empty() && (p.pattern = IndexOfName(PATTERN_NAMES, Paint::PATTERN_MIN,
                                                     Paint::PATTERN_MAX, pattern)) < 0)
    {
        why = "pattern is bands, spine or chevrons";
        return std::string();
    }
    if (!light.empty() && (p.light = IndexOfName(LIGHT_NAMES, 0, Paint::LIGHT_MAX, light)) < 0)
    {
        why = "light is cold, white, warm or amber";
        return std::string();
    }
    return Paint::Format(palette, Paint::Snap(p));
}

std::string DescribeDesigns(const View& view)
{
    if (view.snapshot == nullptr)
        return "No world state yet.\n";
    const std::vector<SavedDesignRow> rows = SavedDesigns(view);
    std::string out = Fmt("DESIGNS saved: %d of %d (save_design adds one; apply_design refits "
                          "the ship you fly to one of its own hull, at a shipyard)\n",
                          (int)rows.size(), Ships::LIBRARY_MAX);
    if (rows.empty())
        out += "  none yet\n";
    for (const SavedDesignRow& r : rows)
    {
        if (!r.known)
        {
            out += Fmt("  \"%s\" -- %s, not known here yet\n", r.name.c_str(), r.id.c_str());
            continue;
        }
        std::string apply;
        if (r.flown)
            apply = "the ship you fly is this design";
        else if (!r.thisHull)
            apply = "for the " + r.hull + "; fly one to apply it";
        else if (r.quote.ok)
            apply = r.quote.toBuy > 0 ? Fmt("apply here, buying %d modules for about %.0f cr",
                                            r.quote.toBuy, r.quote.price)
                                      : std::string("apply here from your own modules");
        else
            apply = "cannot apply: " + r.quote.problem;
        out += Fmt(
            "  \"%s\" -- %s (%s): speed %.0f  turn %.2f  hold %d m3  mining %.1f/s  hull %.0f"
            "  guns %.0f/shot -- %s\n",
            r.name.c_str(), r.hull.c_str(), r.id.c_str(), r.stats.maxSpeed, r.stats.turnSpeed,
            r.stats.cargoCapacity, r.stats.miningRate, r.stats.hull, r.stats.damage, apply.c_str());
    }
    return out;
}

std::string MissionNeeds(const View& view, const Proto::MissionView& m)
{
    if (m.completable)
        return std::string();
    const Proto::PlayerView* p = view.snapshot != nullptr ? &view.snapshot->player : nullptr;
    switch ((MissionType)m.type)
    {
        case MissionType::Bounty:
            if (m.progress < m.targetCount)
                return Fmt("destroy %d more pirate%s", m.targetCount - m.progress,
                           m.targetCount - m.progress == 1 ? "" : "s");
            break;
        case MissionType::Mining:
        {
            int held = 0;
            if (p != nullptr && m.resource >= 0 && m.resource < (int)p->cargoByType.size())
                held = p->cargoByType[m.resource];
            if (held < m.targetCount)
                return Fmt("carry %d %s (the hold has %d)", m.targetCount,
                           ResourceName(ResourceType::FromIndex(m.resource)).c_str(), held);
            break;
        }
        case MissionType::Delivery:
        {
            int held = 0;
            if (p != nullptr && m.resource >= 0 && m.resource < (int)p->cargoByType.size())
                held = p->cargoByType[m.resource];
            if (held < m.targetCount)
                return Fmt("the %d %s you carry for it are not in the hold (it fails when you "
                           "dock without them)",
                           m.targetCount,
                           ResourceName(ResourceType::FromIndex(m.resource)).c_str());
            break;
        }
        case MissionType::Supply:
        {
            int held = 0;
            if (p != nullptr && m.resource >= 0 && m.resource < (int)p->cargoByType.size())
                held = p->cargoByType[m.resource];
            // Delivered by itself where it is ready (#429): beside the site in flight, or docked
            // at any station in its system.
            const std::string what = ResourceName(ResourceType::FromIndex(m.resource));
            const std::string site = SiteName(m);
            if (held < m.targetCount)
                return Fmt("carry %d %s (the hold has %d) to %s in %s%s", m.targetCount,
                           what.c_str(), held, site.c_str(), m.systemName.c_str(),
                           SystemTag(view, m.systemId).c_str());
            if (m.siteId != 0)
                return Fmt("fly beside %s%s, or dock at any station in this system: the %s is "
                           "delivered on arrival",
                           site.c_str(), EntityTag(view, m.siteId).c_str(), what.c_str());
            return Fmt("take the %s to %s in %s%s: it is delivered beside the site, or "
                       "docked at any station there",
                       what.c_str(), site.c_str(), m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str());
        }
        case MissionType::Escort:
            // Where the convoy is now (#430), not where it was when the job was posted.
            if (m.haulerId != 0)
                return Fmt("stay in this system with the convoy's hauler%s until it reaches "
                           "%s%s",
                           EntityTag(view, m.haulerId).c_str(), m.systemName.c_str(),
                           SystemTag(view, m.systemId).c_str());
            if (!m.convoySystemId.empty() && !m.convoyMoving)
                return Fmt("meet the convoy waiting to set out from %s%s, bound for %s",
                           m.convoySystemName.c_str(), SystemTag(view, m.convoySystemId).c_str(),
                           m.systemName.c_str());
            if (!m.convoySystemId.empty())
                return Fmt("%s the convoy in %s%s, bound for %s", m.rode ? "catch up with" : "meet",
                           m.convoySystemName.c_str(), SystemTag(view, m.convoySystemId).c_str(),
                           m.systemName.c_str());
            return Fmt("fly with the convoy until it reaches %s%s", m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str());
        case MissionType::Contract:
        {
            int held = 0;
            if (p != nullptr && m.resource >= 0 && m.resource < (int)p->cargoByType.size())
                held = p->cargoByType[m.resource];
            const std::string what = ResourceName(ResourceType::FromIndex(m.resource));
            if (held < m.targetCount)
                return Fmt("carry %d %s (the hold has %d) to %s in %s%s", m.targetCount,
                           what.c_str(), held, StationName(view, m.destStationId).c_str(),
                           m.systemName.c_str(), SystemTag(view, m.systemId).c_str());
            return Fmt("dock at %s in %s%s", StationName(view, m.destStationId).c_str(),
                       m.systemName.c_str(), SystemTag(view, m.systemId).c_str());
        }
        case MissionType::Siege:
            return Fmt("shoot down %d more besieger%s in %s%s", m.targetCount - m.progress,
                       m.targetCount - m.progress == 1 ? "" : "s", m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str());
        case MissionType::Survey:
            return Fmt("fly to %s%s, undock and scan it (the scanner, %s)", m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str(), view.scannerKey.c_str());
        case MissionType::Raid:
            return Fmt("destroy the %s base going up in %s%s (hidden ones must be scanned out "
                       "first, %s)",
                       FactionName(m.against).c_str(), m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str(), view.scannerKey.c_str());
        case MissionType::Besiege:
            return Fmt("shoot down %d more of the %s defenders in %s%s", m.targetCount - m.progress,
                       FactionName(m.against).c_str(), m.systemName.c_str(),
                       SystemTag(view, m.systemId).c_str());
    }
    return "dock at " + StationName(view, HandInStation(m));
}

std::string JobDue(const View& view, const Proto::MissionView& m)
{
    if (m.deadline <= 0.0 || view.snapshot == nullptr)
        return std::string();
    const double left = m.deadline - view.snapshot->time;
    if (left <= 0.0)
        return "overdue";
    if (left < 120.0)
        return Fmt("due in %.0f s", left);
    return Fmt("due in %.0f min", left / 60.0);
}

std::string ConvoyStatus(const Proto::MissionView& m, const char* arrow)
{
    if ((MissionType)m.type != MissionType::Escort || m.convoySystemId.empty())
        return std::string();
    if (!m.convoyMoving)
        return "waiting at " + m.convoySystemName;
    if (m.haulerId != 0)
        return "with convoy";
    return "en route in " + m.convoySystemName + " " + arrow + " " +
           (m.convoyNextName.empty() ? std::string("its site") : m.convoyNextName);
}

ConvoyPart ConvoyPartOf(const Proto::Snapshot& snap, int entityId)
{
    if (entityId == 0)
        return ConvoyPart::None;
    for (const Proto::MissionView& m : snap.missionActive)
    {
        if ((MissionType)m.type != MissionType::Escort)
            continue;
        if (m.haulerId == entityId)
            return ConvoyPart::Hauler;
        for (int id : m.convoyEscortIds)
            if (id == entityId)
                return ConvoyPart::Escort;
    }
    return ConvoyPart::None;
}

std::string DescribeMissions(const View& view)
{
    if (view.snapshot == nullptr)
        return "No world state yet.\n";
    const Proto::Snapshot& snap = *view.snapshot;
    std::string            out;

    if (!snap.player.docked)
        out += "OFFERS  none: the job board is at a station; dock to see its work\n";
    else if (snap.missionOffers.empty())
        out += "OFFERS  this station has no work on its board\n";
    else
    {
        // By each offer's own number (#425), which stays the same while it is on the board:
        // the place in the list does not, and taking "the third" took another job.
        out += Fmt("OFFERS at %s -- accept_mission takes the number\n",
                   StationName(view, snap.player.dockedStationId).c_str());
        for (const Proto::MissionView& m : snap.missionOffers)
            out += MissionLine(view, (size_t)m.offerId, m);
    }

    if (snap.missionActive.empty())
    {
        out += "ACTIVE  none\n";
        return out;
    }
    out += "ACTIVE -- complete_mission takes the number\n";
    for (size_t i = 0; i < snap.missionActive.size(); i++)
    {
        const Proto::MissionView& m = snap.missionActive[i];
        out += MissionLine(view, i, m);
        if ((MissionType)m.type == MissionType::Bounty || IsSiegeJob((MissionType)m.type))
            out += Fmt("       progress %d/%d\n", m.progress, m.targetCount);
        if (m.completable)
            out += (MissionType)m.type == MissionType::Supply
                       ? "       READY: delivered on the next pass, or hand it in now\n"
                   : IsPlanJob((MissionType)m.type) ? "       READY TO HAND IN, anywhere\n"
                                                    : "       READY TO HAND IN here\n";
        else
            out += "       needs: " + MissionNeeds(view, m) + "\n";
    }
    return out;
}

std::string DescribeInventory(const View& view, const std::string& account)
{
    if (view.snapshot == nullptr)
        return "No world state yet.\n";
    const Proto::Snapshot&          snap = *view.snapshot;
    const Proto::PlayerView&        p = snap.player;
    static const std::vector<float> NO_PRICES;
    const std::vector<float>&       prices = p.docked ? snap.marketPrices : NO_PRICES;
    const auto  all = view.layout != nullptr ? InventoryList::Reachable(snap, *view.layout, account)
                                             : InventoryList::Reachable(p);
    std::string out =
        p.docked ? Fmt("INVENTORY docked at %s\n", StationName(view, p.dockedStationId).c_str())
                 : std::string("INVENTORY in space\n");
    const InventoryList::Reserved reserved = InventoryList::ReservedFor(snap);
    for (size_t ci = 0; ci < all.size(); ci++)
    {
        const InventoryList::Container& c = all[ci];
        // A division shares the structure's room with the others: that room is said once, and
        // each division says only what it holds (#555).
        if (c.pool > 0 && (ci == 0 || all[ci - 1].pool == 0))
            out += Fmt("Storage %d / %d m3, shared by its divisions\n", c.poolUsed, c.pool);
        if (c.pool > 0)
            out += Fmt("%s (%s) %d m3", c.name.c_str(), c.id.c_str(), c.Used());
        else
            out += Fmt("%s (%s) %s", c.name.c_str(), c.id.c_str(),
                       InventoryList::Room(c.Used(), c.capacity).c_str());
        if (c.ore > 0)  // (#572)
            out += Fmt(" [ore hold %d of it: %d / %d, mined goods only]", c.ore,
                       std::min(c.OreUsed(), c.ore), c.ore);
        if (c.id == "hangar")  // (#472)
        {
            const Proto::HangarView& h = p.hangar;
            // A member's hangar in a corporation's structure has no rent: only the free room.
            if (h.rentPerUnit <= 0.0 || h.periodDays <= 0.0)
                out += Fmt(" [%d m3, free: no rent here%s]", h.free,
                           h.owed > 0.0 ? Fmt(", CLOSED: %.0f cr owed", h.owed).c_str() : "");
            else
                out += Fmt(" [%d free + %d rented, at most %d here; rent %.1f cr per m3 "
                           "every %.0f days%s]",
                           h.free, h.rented, h.most, h.rentPerUnit, h.periodDays,
                           h.owed > 0.0 ? Fmt(", CLOSED: %.0f cr owed", h.owed).c_str() : "");
        }
        const auto rows = InventoryList::Rows(c, prices);
        if (rows.empty())
            out += ": empty";
        for (size_t i = 0; i < rows.size(); i++)
        {
            const InventoryList::Row& r = rows[i];
            out += Fmt("%s %s", i == 0 ? ":" : ",", InventoryList::Units(r.type, r.amount).c_str());
            if (c.id == "hold" && reserved.Of(r.type) > 0)
                out += " [" + reserved.Note(r.type) + "]";
            if (r.price > 0.0f)
                out += Fmt(" (%.1f cr each here, %.0f cr)", r.price, r.value);
        }
        out += "\n";
    }
    // Hangars at stations that refuse the pilot now, and what fetching them costs (#472).
    auto goodsText = [](const std::vector<int>& g)
    {
        const std::string t = InventoryList::DescribeUnits(g);
        return t.empty() ? std::string("nothing") : t;
    };
    for (const Proto::LockedHangarView& l : p.locked)
    {
        out += Fmt("%s: your hangar at %s, %s (key %s) holds %s; ",
                   l.hostile ? "OUT OF REACH" : "ELSEWHERE", l.name.c_str(), l.system.c_str(),
                   l.key.c_str(), goodsText(l.goods).c_str());
        out += l.why.empty()
                   ? Fmt("request_delivery brings it here for %.0f cr in %.0f h\n", l.fee, l.hours)
                   : "it cannot be fetched: " + l.why + "\n";
    }
    for (const Proto::ShipmentView& s : p.shipments)
        out += Fmt("IN TRANSIT: %s from %s to %s, %.0f h to go\n", goodsText(s.goods).c_str(),
                   s.from.c_str(), s.to.c_str(), s.hours);
    if (all.size() > 1)
        out += "Move goods between them with move_goods, naming each by the id in brackets.\n";
    if (!p.docked)
        out += "In space, jettison puts goods from the hold into a can beside the ship.\n";
    else if (p.docked && all.size() == 1)
        out += "Nothing here keeps goods for you but the hold.\n";
    return out;
}

std::string DescribeAssets(const std::vector<Proto::AssetView>& assets)
{
    if (assets.empty())
        return "ASSETS: you keep nothing anywhere\n";
    std::string out = Fmt("ASSETS in %d places\n", (int)assets.size());
    for (const Proto::AssetView& a : assets)
    {
        const std::string goods = InventoryList::DescribeUnits(a.goods);
        out += Fmt("  %s [%s]%s%s%s: %s%s%s\n", a.name.c_str(), a.kind.c_str(),
                   a.systemName.empty() ? "" : " in ", a.systemName.c_str(),
                   a.system.empty() ? "" : Fmt(" (%s)", a.system.c_str()).c_str(),
                   goods.empty() ? "empty" : goods.c_str(), a.note.empty() ? "" : " -- ",
                   a.note.c_str());
    }
    return out;
}

std::string DescribeOffer(const Proto::OfferView& o, const char* indent)
{
    // A ship is named as the hangar names it ("Hauler", "Hauler #2"); a structure by its number.
    std::string out = std::string(indent) + (o.kind == "ship" ? "SHIP " : "STRUCTURE ") + o.title +
                      (o.kind == "ship" ? "  [ship: \"" + o.title + "\"]"
                       : o.ref.empty()  ? std::string()
                                        : "  [structure " + o.ref + "]") +
                      "\n";
    for (const std::string& l : o.lines)
        out += std::string(indent) + "    " + l + "\n";
    if (!o.problem.empty())
        out += std::string(indent) + "    CANNOT BE TRADED NOW: " + o.problem + "\n";
    return out;
}

std::string DescribeOffers(const std::vector<Proto::OfferView>& offers)
{
    if (offers.empty())
        return "Nothing of yours can go in a deal here: a ship must be parked at this station "
               "(not the one you fly, not the starter), a structure must stand in this system.\n";
    std::string out =
        "YOU MAY OFFER HERE (ships by name with give_ship / ship, structures by number "
        "with give_structure / structure)\n";
    for (const Proto::OfferView& o : offers)
        out += DescribeOffer(o, "  ");
    return out;
}

std::string DescribeDestinations(const std::vector<std::string>& destinations, double postingFee)
{
    std::string out;
    if (postingFee > 0.0)
        out += "POSTING a contract costs " + Exchange::FeeText(postingFee) +
               ", and the goods and any reward are held from the moment it is posted\n";
    if (destinations.empty())
        return out + "No station you know keeps hangars to send a courier contract to.\n";
    out += "COURIER DESTINATIONS you may name (dest: the whole line, or just the station's name "
           "when only one of them has it)\n";
    for (const std::string& d : destinations)
        out += "  " + d + "\n";
    return out;
}

std::string DescribeTrade(const Proto::TradeView& t)
{
    std::string out;
    for (const std::string& who : t.invites)
        out += "TRADE  " + who + " asks to trade: deal_act open with " + who + " to accept\n";
    if (!t.asking.empty())
        out += "TRADE  you asked " + t.asking + " to trade; it opens when they accept\n";
    if (t.with.empty())
        return out;
    auto side = [&](const Proto::TradeSideView& v, const char* who)
    {
        std::string line = Fmt("       %s offers: ", who);
        std::string items;
        auto add = [&](const std::string& part) { items += (items.empty() ? "" : ", ") + part; };
        for (const Exchange::GoodLine& g : v.goods)
            add(Fmt("%d %s", g.amount, ResourceName(ResourceType::FromIndex(g.type)).c_str()) +
                (g.from.empty() || g.from == "hold" ? "" : " (from " + g.from + ")"));
        if (v.credits > 0)
            add(Fmt("%lld cr", v.credits));
        for (const Exchange::ChartLine& c : v.charts)
            add("a chart: " + c.text);
        for (const Proto::OfferView& o : v.assets)
            add(std::string(o.kind == "ship" ? "the ship " : "the structure ") + o.title);
        line += items.empty() ? "nothing" : items;
        line += v.confirmed ? "  [CONFIRMED]" : "  [not confirmed]";
        line += "\n";
        for (const Proto::OfferView& o : v.assets)
            line += DescribeOffer(o, "         ");
        return line;
    };
    out += Fmt("TRADE  with %s, revision %d (a confirm must carry it; any change moves it); fee "
               "%s each\n",
               t.with.c_str(), t.rev, Exchange::FeeText(t.fee).c_str());
    out += side(t.mine, "you");
    out += side(t.theirs, t.with.c_str());
    if (!t.problem.empty())
        out += "       not settled: " + t.problem + "\n";
    return out;
}

std::string DescribeBoard(const std::vector<Proto::DealView>& board, double now)
{
    std::string out;
    for (const Proto::DealView& d : board)
    {
        auto bundle = [](const std::vector<Exchange::GoodLine>& goods, long long credits,
                         const std::vector<std::string>& charts)
        {
            std::string items;
            auto        add = [&](const std::string& part)
            { items += (items.empty() ? "" : ", ") + part; };
            for (const Exchange::GoodLine& g : goods)
                add(Fmt("%d %s", g.amount, ResourceName(ResourceType::FromIndex(g.type)).c_str()));
            if (credits > 0)
                add(Fmt("%lld cr", credits));
            for (const std::string& c : charts)
                add("a chart (" + c + ")");
            return items.empty() ? std::string("nothing") : items;
        };
        if (d.kind == "courier")
        {
            // A courier contract (#473 slice 4): goods carried to a station for a reward, the
            // collateral the courier puts up and how much of the goods' value it covers.
            out += Fmt("#%d  COURIER %s%s at %s%s: carry %s to %s for a reward of %lld cr; "
                       "collateral %lld cr, which covers %.0f%% of the goods' %.0f cr value there; "
                       "%.1f days left",
                       d.id, d.issuer.c_str(), d.to.empty() ? "" : (" -> " + d.to).c_str(),
                       d.place.c_str(), d.here ? " (here)" : "", bundle(d.give, 0, {}).c_str(),
                       d.dest.c_str(), d.giveCredits, d.collateral, d.cover * 100.0, d.value,
                       (d.deadline - now) / 86400.0);
            // Whose risk the cover is: what it does not cover of the goods is the issuer's to lose
            // if the courier does not deliver; the courier's own risk is the collateral itself.
            if (d.cover < 0.5 && d.value > 0.0 && d.carrier.empty() && !d.carried)
                out += d.mine ? "; RISK (yours): if the courier does not deliver you lose the "
                                "rest of the goods' value"
                              : "; the issuer bears the rest of the goods' value if they are lost "
                                "(your risk is the collateral you would put up)";
            if (d.fee > 0.0)
                out += "; market fee out of the reward " + Exchange::FeeText(d.fee);
            if (d.quoteFee > 0.0)
                out += Fmt("; for comparison, the freight service charges %.0f cr and takes %.0f h",
                           d.quoteFee, d.quoteHours);
            else if (!d.quoteWhy.empty())
                out += "; the freight service will not carry it (" + d.quoteWhy + ")";
            if (!d.carrier.empty())
                out += "; carried by " + d.carrier;
            if (d.carried)
                out += d.canDeliver ? "  [you carry it, and you are at the destination: "
                                      "deal_act deliver with id]"
                                    : "  [you carry it: " + d.why + "]";
            else if (d.mine && d.carrier.empty())
                out += d.canService ? "  [yours: deal_act cancel with id, or service with id to "
                                      "send it by the freight service instead]"
                                    : "  [yours: deal_act cancel with id]";
            else if (d.mine)
                out += "  [yours, being carried]";
            else if (d.canAccept)
                out += "  [you can take it and carry it: deal_act accept with id]";
            else if (!d.why.empty())
                out += "  [not now: " + d.why + "]";
            if (!d.note.empty())
                out += "  NOTE: " + d.note;
            out += "\n";
            continue;
        }
        std::string gives = bundle(d.give, d.giveCredits, d.giveCharts);
        for (const Proto::OfferView& o : d.giveAssets)
            gives = (gives == "nothing" ? std::string() : gives + ", ") +
                    (o.kind == "ship" ? "the ship " : "the structure ") + o.title;
        out += Fmt("#%d  %s%s at %s%s: gives %s, for %s; ", d.id, d.issuer.c_str(),
                   d.to.empty() ? "" : (" -> " + d.to).c_str(), d.place.c_str(),
                   d.here ? " (here)" : "", gives.c_str(), bundle(d.ask, d.askCredits, {}).c_str());
        out += Fmt("%.1f days left; market fee to take it ", (d.deadline - now) / 86400.0) +
               Exchange::FeeText(d.fee);
        if (d.mine)
            out += "  [yours: deal_act cancel with id]";
        else if (d.canAccept)
            out += "  [you can take it: deal_act accept with id]";
        else if (!d.why.empty())
            out += "  [not now: " + d.why + "]";
        if (!d.note.empty())
            out += "  WARNING: " + d.note;
        out += "\n";
        for (const Proto::OfferView& o : d.giveAssets)
            out += DescribeOffer(o, "      ");
    }
    return out;
}

std::string DescribeHangar(const View& view)
{
    if (view.snapshot == nullptr)
        return "No world state yet.\n";
    const Proto::PlayerView&     p = view.snapshot->player;
    const std::vector<ShipType>& catalog = GetShipCatalog();

    // Outside a station the prices are the catalog's: what a station charges depends on who
    // owns it, and there is no station to ask.
    const FactionId sf = DockedFaction(view);
    const float     standing =
        (size_t)sf.Index() < p.reputation.size() ? p.reputation[(size_t)sf.Index()] : 0.0f;
    const float mul = p.docked ? ShipPriceMultiplier(Factions::TierOf(standing)) : 1.0f;

    std::string out =
        p.docked
            ? Fmt("HANGAR at %s, owned by %s -- money %.0f cr\n",
                  StationName(view, p.dockedStationId).c_str(), FactionName(sf).c_str(), p.money)
            : Fmt("HANGAR -- money %.0f cr; dock at a station to buy or switch ships\n", p.money);
    // What the account owns, ship by ship (#572): each has its own key, which switch_ship and
    // insure_ship take; the hull's name says what it is, and "#2" the second of a kind.
    for (size_t k = 0; k < p.ownedShips.size(); k++)
    {
        const int key = p.ownedShips[k];
        const int hull = ShipHull(key);
        if (hull < 0 || hull >= (int)catalog.size())
            continue;
        const ShipType& t = catalog[(size_t)hull];
        std::string     status;
        if (key == p.shipIndex)
            status = "FLYING";
        else if (k < p.shipHere.size() && !p.shipHere[k])
            status = "owned, parked at " +
                     (k < p.shipPlaces.size() ? p.shipPlaces[k] : std::string("elsewhere")) +
                     " -- switch there";
        else
            status = "owned, switch_ship for free";
        // The hull's numbers are its design's (#279 step 5), the ones the server flies it by
        // -- and an owned one's are its own, refitted or not (#279 fitting).
        ShipStats st = t.stats;
        if (k < p.shipDesigns.size() && p.shipDesigns[k] != t.stats.design &&
            StatsOfDesign(p.shipDesigns[k], st))
            status += ", refitted";
        const std::string name =
            t.name + (key / SHIP_STRIDE > 0 ? Fmt(" #%d", key / SHIP_STRIDE + 1) : std::string());
        out += Fmt("  [%d] %-8s speed %.0f  turn %.1f  hold %d m3  mining %.1f/s  hull %.0f  "
                   "guns %.0f/shot  %s\n",
                   key, name.c_str(), st.maxSpeed, st.turnSpeed, st.cargoCapacity, st.miningRate,
                   st.hull, st.damage, status.c_str());
        // What losing it would cost, and what insurance would do about it (#344).
        const InsuranceQuote q = QuoteInsurance(view, key);
        std::string          line = Fmt("       worth %.0f cr here; ", q.value);
        if (q.cover > 0.0)
            line += Fmt("insured for %.0f cr (pays %.0f if lost)", q.cover,
                        InsurancePayout(q.cover, q.value));
        else if (q.value > 0.0)
            line += "NOT insured";
        else
            line += "free to replace";
        if (q.problem.empty())
            line += Fmt("; insure_ship covers %.0f for %.0f cr", q.value, q.premium);
        out += line + "\n";
    }
    // ...and every hull there is to buy, as many of each as the pilot can pay for.
    out += "  FOR SALE (buy_ship by name; owning several of a kind is fine):\n";
    for (size_t i = 0; i < catalog.size(); i++)
    {
        const ShipType&   t = catalog[i];
        const std::string status = p.docked
                                       ? Fmt("for sale %.0f cr%s", t.price * mul,
                                             p.money >= t.price * mul ? "" : " (cannot afford)")
                                       : Fmt("list price %.0f cr", t.price);
        out +=
            Fmt("  [%d] %-8s speed %.0f  turn %.1f  hold %d m3  mining %.1f/s  hull %.0f  "
                "guns %.0f/shot  %s\n",
                (int)i, t.name.c_str(), t.stats.maxSpeed, t.stats.turnSpeed, t.stats.cargoCapacity,
                t.stats.miningRate, t.stats.hull, t.stats.damage, status.c_str());
    }
    out += "  Losing a ship loses its hull, its fit and its cargo; the starter is free and "
           "always yours.\n";
    return out;
}

InsuranceQuote QuoteInsurance(const View& view, int shipKey)
{
    InsuranceQuote               q;
    const std::vector<ShipType>& catalog = GetShipCatalog();
    const int hull = ShipHull(shipKey);  // the ship's hull; its key tells it apart
    if (view.snapshot == nullptr || hull < 0 || hull >= (int)catalog.size())
    {
        q.problem = "no such hull";
        return q;
    }
    const Proto::PlayerView& p = view.snapshot->player;
    const ShipType&          t = catalog[(size_t)hull];
    q.hull = t.name;
    std::string design = t.stats.design;
    for (size_t k = 0; k < p.ownedShips.size(); k++)
        if (p.ownedShips[k] == shipKey)
        {
            q.owned = true;
            if (k < p.shipDesigns.size())
                design = p.shipDesigns[k];
            if (k < p.insured.size())
                q.cover = p.insured[k];
        }
    // The server's sum (ShipValue), at the prices the snapshot shows.
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    const Ships::Design*    stock = ships.FindDesign(t.stats.design);
    const Ships::Design*    flown = Archetypes::FindDesign(design);
    q.value = stock != nullptr
                  ? ShipValue(ships, t.price, *stock, flown != nullptr ? *flown : *stock,
                              view.snapshot->marketPrices)
                  : t.price;
    q.premium = std::ceil(InsurancePremium(q.value, q.cover));
    q.payout = InsurancePayout(q.value, q.value);
    // In the server's order (Simulation::InsureShip).
    if (!p.docked)
        q.problem = "insurance is bought docked at a station";
    else if (!q.owned)
        q.problem = "you do not own a " + t.name;
    else if (q.value <= 0.0)
        q.problem = "a stock " + t.name + " is free and needs no insurance";
    else if (q.cover >= q.value)
        q.problem = Fmt("the %s is covered for %.0f cr already", t.name.c_str(), q.cover);
    else if (p.money < q.premium)
        q.problem = Fmt("it costs %.0f cr and you have %.0f cr", q.premium, p.money);
    return q;
}

std::string DescribeScan(const View& view)
{
    if (view.snapshot == nullptr)
        return std::string();
    const Proto::ScanView& scan = view.snapshot->player.scan;
    const double           now = view.snapshot->time;
    auto                   name = [&](const std::string& id)
    {
        if (view.universe != nullptr)
            for (const WorldLoader::SystemInfo& si : view.universe->systems)
                if (si.id == id)
                    return si.name + " (" + id + ")";
        return id;
    };
    std::string out;
    out += Fmt("SCANNER power %.2f a pass (a signature resolves at 1.0)\n", scan.power);
    if (scan.until > now)
        out += Fmt("SCAN   a pass is under way, %.0fs left\n", scan.until - now);
    if (!scan.sigs.empty())
    {
        out += "SIGNATURES\n";
        for (const Proto::SignatureView& g : scan.sigs)
            if (g.progress < 1.0f)
                out += Fmt("  %s  unresolved, %d%% -- scan again\n", g.code.c_str(),
                           (int)(g.progress * 100.0f));
            else
            {
                const std::string to = g.dest.empty() ? std::string() : " to " + name(g.dest);
                out +=
                    Fmt("  %s  %s%s  [id %d]\n", g.code.c_str(), g.kind.c_str(), to.c_str(), g.id);
            }
    }
    // The roaming holes this pilot knows, anywhere: routes of theirs.
    if (view.universe != nullptr)
        for (const WorldLoader::SystemLink& l : view.universe->links)
            if (l.kind == "hole")
                out += Fmt("HOLE   %s <-> %s  ships up to %.0f t, closes in %.1f h\n",
                           name(l.a).c_str(), name(l.b).c_str(), l.maxMass,
                           std::max(0.0, l.closesAt - now) / 3600.0);
    return out;
}

std::string DescribeLoss(const Proto::LossView& loss)
{
    if (loss.seq <= 0)
        return std::string();
    std::string out =
        Fmt("LAST LOSS  your %s, destroyed in %s", loss.hull.c_str(), loss.system.c_str());
    if (loss.value > 0.0)
        out += Fmt(", worth %.0f cr", loss.value);
    if (loss.cargo > 0)
        out += Fmt(", with %d cargo", loss.cargo);
    if (loss.paid > 0.0)
        out += Fmt("; insurance paid %.0f cr", loss.paid);
    else if (loss.value > 0.0)
        out += "; not insured";
    out += loss.wokeAt.empty() ? std::string("; you fly the starter now")
                               : "; you woke docked at " + loss.wokeAt + " in the starter";
    return out + "\n";
}

std::string DescribeAge(double seconds)
{
    seconds = std::max(0.0, seconds);
    if (seconds < 60.0)
        return "just now";
    if (seconds < 3600.0)
        return Fmt("%dm ago", (int)(seconds / 60.0));
    if (seconds < 48.0 * 3600.0)
        return Fmt("%dh %dm ago", (int)(seconds / 3600.0), (int)(seconds / 60.0) % 60);
    return Fmt("%dd ago", (int)(seconds / 86400.0));
}

std::string DescribeObserved(const WorldLoader::SystemInfo& si, double now)
{
    if (!si.charted)
        return std::string();
    const WorldLoader::Sighting& o = si.observed;
    if (!o.Observed())
        return "nothing seen there yet";
    int stations = 0, structures = 0, sites = 0, markets = 0;
    for (const WorldLoader::SeenObject& s : o.seen)
    {
        if (s.kind == "station")
            stations++;
        else if (s.building)
            sites++;
        else
            structures++;
        markets += s.market ? 1 : 0;
    }
    structures += o.more;  // beyond the summary's bound: counted, not named
    std::string what;
    auto        add = [&](int n, const char* one, const char* many)
    {
        if (n > 0)
            what += Fmt("%s%d %s", what.empty() ? "" : ", ", n, n == 1 ? one : many);
    };
    add(stations, "station", "stations");
    add(structures, "structure", "structures");
    add(sites, "site", "sites");
    if (what.empty())
        what = "nothing standing";
    if (markets > 0)
        what += Fmt(" (%d %s)", markets, markets == 1 ? "market" : "markets");
    if (si.observedLive)
        return what + "  -- live";
    // Seen before its region drifted away and came back (#431 slice 15): to be looked at again.
    return what + "  -- as of " + DescribeAge(now - o.at) +
           (o.outdated ? ", before it drifted: outdated" : "");
}

std::string Compass(float dx, float dy)
{
    if (std::fabs(dx) < 0.001f && std::fabs(dy) < 0.001f)
        return "--";
    // World y grows downward, so north (up on screen) is -y. Doing this here once keeps
    // every caller from having to remember the flip.
    static const char* points[] = { "E", "SE", "S", "SW", "W", "NW", "N", "NE" };
    float              deg = std::atan2(dy, dx) * 180.0f / 3.14159265f;
    if (deg < 0.0f)
        deg += 360.0f;
    int idx = (int)((deg + 22.5f) / 45.0f) % 8;
    return points[idx];
}

std::string ChartsOf(const WorldLoader::SystemInfo& si)
{
    std::string out;
    FactionId   by;
    if (!si.chartedBy.empty())
        out = "charted by " + (Factions::Find(si.chartedBy, by) ? FactionName(by) : si.chartedBy);
    if (!si.discoverer.empty())
        out += (out.empty() ? "" : ", ") + std::string("found by ") + si.discoverer;
    return out;
}

std::string DriftOf(const WorldLoader::SystemInfo& si)
{
    return si.drifted ? "drifted away: no way there" : std::string();
}

std::string NextHint(const View& view)
{
    if (view.snapshot == nullptr)
        return std::string();
    const Proto::Snapshot& snap = *view.snapshot;
    Goal::State            s;
    s.docked = snap.player.docked;
    s.dockedStationId = snap.player.dockedStationId;
    s.offers = (int)snap.missionOffers.size();
    s.roomForMore = (int)snap.missionActive.size() < MissionSystem::MAX_ACTIVE;
    for (const MissionList::Row& r : MissionList::Build(view, MissionList::Board::Active))
    {
        Goal::Mission m;
        m.title = r.title;
        m.ready = r.ready;
        m.needs = r.needs;
        m.handInId = r.handInId;
        m.handInName = r.handInName;
        m.anywhere = r.job && !r.supply;
        m.supply = r.supply;
        m.aboard = r.aboard;
        s.active.push_back(std::move(m));
    }
    float best = 0.0f;
    for (const Proto::EntitySnapshot& e : snap.entities)
    {
        if (e.kind != EntityKind::Station)
            continue;
        const float d = std::hypot(e.pos.x - snap.player.pos.x, e.pos.y - snap.player.pos.y);
        if (s.nearestStationId == 0 || d < best)
        {
            best = d;
            s.nearestStationId = e.id;
            s.nearestStationName = e.name;
        }
    }
    const Goal::Prompt goal = Goal::Next(s);
    if (!view.forPlayer && goal.step == Goal::Step::TakeMission)
    {
        const int id = MissionList::FirstDelivery(view);
        for (const auto& m : snap.missionOffers)
            if (id && m.offerId == id)
                return Fmt("Take delivery [%d] to %s (cargo loads on acceptance)", id,
                           StationName(view, m.destStationId).c_str());
        return "Choose an offer from the station board";
    }
    if (!view.forPlayer && goal.step == Goal::Step::HandIn)
        for (size_t i = 0; i < s.active.size(); ++i)
            if (s.active[i].ready && !s.active[i].supply)
                return Fmt("Hand in [%d] %s with complete_mission", (int)i,
                           s.active[i].title.c_str());
    return goal.text;
}

std::string Describe(const View& view, Detail detail)
{
    if (view.snapshot == nullptr)
        return "No world state yet.\n";

    const Proto::Snapshot&   snap = *view.snapshot;
    const Proto::PlayerView& p = snap.player;
    std::string              out;

    // --- Where we are -------------------------------------------------------
    std::string sysName = snap.systemId;
    std::string sysExtra;
    if (view.universe != nullptr)
    {
        for (const WorldLoader::SystemInfo& si : view.universe->systems)
            if (si.id == snap.systemId)
            {
                sysName = si.name;
                sysExtra = Fmt("  security %.2f", si.security);
                const std::string charts = ChartsOf(si);
                if (!charts.empty())
                    sysExtra += "  " + charts;
                break;
            }
    }
    if (view.galaxy != nullptr)
    {
        for (const Proto::GalaxySystemStat& g : view.galaxy->systems)
            if (g.id == snap.systemId)
            {
                // A corporation's system says whose, and what its markets take (#431 slice 5).
                sysExtra +=
                    !g.holder.empty()
                        ? Fmt("  held by %s [%s], tax %g%%", g.holderName.c_str(),
                              g.holderTicker.c_str(),
                              std::round(g.FeeOr((float)Goods::Rules().fee) * 1000.0f) / 10.0f)
                        : "  controlled by " + FactionName(g.controller);
                // ...and whether your corporation may lay a claim or besiege here (#431 D3).
                if (g.front)
                    sysExtra += ", front open to your corporation";
                break;
            }
    }
    // Only print the id alongside the name when they differ — without the galaxy index
    // loaded they are the same string, and "core (core)" is noise.
    out += sysName == snap.systemId ? Fmt("SYSTEM %s%s\n", sysName.c_str(), sysExtra.c_str())
                                    : Fmt("SYSTEM %s (%s)%s\n", sysName.c_str(),
                                          snap.systemId.c_str(), sysExtra.c_str());

    // What building here takes (#431 slice 6): the holder's licence, a weekly rent.
    if (!p.licence.holder.empty())
    {
        const Proto::LicenceView& l = p.licence;
        const std::string         whose = l.party == "you" ? "yours" : l.party + "'s";
        out += Fmt("       building here takes a licence from %s, %.0f cr every %.0f days (sold "
                   "docked at %s); %s: ",
                   l.holder.c_str(), l.rent, l.periodDays,
                   l.where.empty() ? "its stations" : l.where.c_str(), whose.c_str());
        out += l.state == "licensed" ? Fmt("paid, %.0fh more", (l.until - snap.time) / 3600.0)
               : l.state == "unpaid"
                   ? Fmt("UNPAID, lapses in %.0fh", (l.until - snap.time) / 3600.0)
               : l.state == "trespass" ? std::string("LAPSED, trespassing")
                                       : std::string("none");
        if (!l.admitted)
            out += " -- not granted: " + l.why;
        else if (!l.canPay)
            out += " -- your corporation's CEO or a director buys it";
        out += "\n";
    }

    // --- What we are flying -------------------------------------------------
    // Docked is attached: the ship goes round with a station on an orbit (#298).
    const char* mode = p.docked ? "docked (attached, moves with the station)"
                                : (p.warpPhase != 0 ? "in warp" : "flying");
    out += Fmt("SHIP   hull %.0f/%.0f  armour %.0f/%.0f  shields %.0f/%.0f  %s  "
               "money %.0f cr\n",
               p.hull, p.maxHull, p.armour, p.maxArmour, p.shields, p.maxShields,
               InventoryList::HoldLine(p.cargoUsed, p.cargoCap).c_str(), p.money);
    // The capacitor every active module draws on, and the shield's wait after a hit (#619 slice 4).
    if (p.maxEnergy > 0.0f)
        out += Fmt("       capacitor %.0f/%.0f (refills %.0f/s)%s\n", p.energy, p.maxEnergy,
                   p.recharge,
                   p.shieldWait > 0.05f && p.shields < p.maxShields
                       ? Fmt("  shield refills in %.0fs", std::ceil(p.shieldWait)).c_str()
                       : "");
    if (p.oreCap > 0)
        out += Fmt("       ore hold: %d of the hold's m3 takes mined goods only\n", p.oreCap);
    out += Fmt("       %s  stabilizer %s  weapons %s  mining %s%s\n", mode,
               p.stabilizer ? "on" : "off", p.weaponOn ? "ARMED" : "off", p.mining ? "on" : "off",
               p.autopilot ? "  autopilot engaged" : "");
    out += "       livery " + DescribeLivery(p.livery) + "\n";
    // The module bar (#619 slice 3): every active module by its slot, as the `module` tool
    // numbers them -- on or off, its weapon group, the run in progress, and why an idle one is.
    if (!p.modules.empty())
    {
        out += "MODULES (the module tool switches a slot or a group; a cycle always completes)\n";
        for (size_t i = 0; i < p.modules.size(); ++i)
        {
            const Proto::ModuleView& m = p.modules[i];
            out += Fmt("       %d  %s  %s  %s", (int)i + 1, m.id.c_str(),
                       Ships::KindName((Ships::ModuleKind)m.kind), m.on ? "ON" : "off");
            if (m.kind == (int)Ships::ModuleKind::Weapon)
                out += Fmt("  group %d", m.group);
            if (m.cycle > 0.0f)
                out += Fmt("  cycle %.1fs%s", m.cycle,
                           m.left > 0.0f ? Fmt(" (%.1fs left)", m.left).c_str() : "");
            if (m.energy > 0.0f)
                out += Fmt("  %.1f energy a cycle", m.energy);
            if (m.ammo >= 0)
                out += Fmt("  ammo %d", m.ammo);
            if (!m.why.empty())
                out += "  waiting: " + m.why;
            out += "\n";
        }
    }
    out += DescribeTrade(p.trade);  // (#473)
    if (!p.board.empty())
        out += Fmt("CONTRACTS  %d exchange contract%s here or yours: the deals tool lists them\n",
                   (int)p.board.size(), p.board.size() == 1 ? "" : "s");
    // Under the law (#431 slice 10), once there is anything to say.
    if (p.criminalLeft > 0.0)
    {
        const int left = (int)std::ceil(p.criminalLeft);
        out += Fmt("LAW    CRIMINAL for %d:%02d -- anyone may shoot you, police chase you, lawful "
                   "docks refuse you  security status %+.1f\n",
                   left / 60, left % 60, p.securityStatus);
    }
    else if (p.securityStatus != 0.0f)
        out += Fmt("LAW    security status %+.1f\n", p.securityStatus);
    // How a crime is treated before it is done (#651): the safety level, set by the safety
    // parameter of lock and attack.
    out += p.safety == 0   ? "SAFETY green: a criminal act is refused\n"
           : p.safety == 1 ? "SAFETY yellow: a criminal act is asked about, then allowed\n"
                           : "SAFETY red: a criminal act is allowed\n";
    // What to do next (#364, #649): the line the client draws under the location plate, worked
    // out by the same rules from the same lists, so an agent is told what a newcomer is.
    {
        const std::string next = NextHint(view);
        if (!next.empty())
            out += "NEXT   " + next + "\n";
    }
    // A standing hold runs until something releases it (#157, #298), so say it is running.
    // A keep is said as what it does (#309): this distance from that object.
    if (p.holdMode == 2)
        out += Fmt("       holding: %.0f from object %d\n", p.holdRange, p.holdTargetId);
    else if (p.holdMode != 0)
        out += Fmt("       holding: %s object %d at %.0f\n",
                   p.holdMode == 1 ? "orbiting" : "following", p.holdTargetId, p.holdRange);

    // Cargo by name, so an agent can decide what to sell without a second call: units, then the
    // room they take (#650), and the ones a mission needs marked as reserved.
    if (!p.cargoByType.empty())
    {
        std::string                   cargo;
        const auto&                   types = AllResourceTypes();
        const InventoryList::Reserved reserved = InventoryList::ReservedFor(snap);
        for (size_t i = 0; i < types.size() && i < p.cargoByType.size(); i++)
            if (p.cargoByType[i] > 0)
            {
                cargo +=
                    (cargo.empty() ? "" : ", ") + InventoryList::Units(types[i], p.cargoByType[i]);
                if (reserved.Of(types[i]) > 0)
                    cargo += " [" + reserved.Note(types[i]) + "]";
            }
        if (!cargo.empty())
            out += "CARGO  " + cargo + "\n";
    }
    // The storage docked at, when it is the pilot's side's (#438): what store_cargo and
    // take_cargo move.
    if (p.storageCap > 0)
    {
        const std::string kept = InventoryList::DescribeUnits(p.storedByType);
        // Room, as the hold and the hangar count: all of it, in every division and hangar.
        out += Fmt("STORAGE %s", InventoryList::Room(p.storageUsed, p.storageCap).c_str()) +
               (kept.empty() ? "" : "  " + kept) + "\n";
        // A corporation's storage by division, as a role sees it (#472 slice 5).
        for (const Proto::DivisionView& d : p.divisions)
        {
            const int n = InventoryList::Volume(d.goods);
            out += Fmt("  %s (%s) %d m3%s%s\n", d.name.c_str(),
                       d.id == "shared" ? "storage" : ("storage:" + d.id).c_str(), n,
                       d.canPut ? "" : ", no put", d.canTake ? "" : ", no take");
        }
    }
    // The last ship lost (#344): an agent that wakes somewhere else in a smaller ship is told
    // why on every look, not only in the event that said it once.
    out += DescribeLoss(p.loss);
    out += DescribeScan(view);

    // --- What is around us --------------------------------------------------
    std::vector<Seen> seen;
    seen.reserve(snap.entities.size());
    for (const Proto::EntitySnapshot& e : snap.entities)
    {
        float dx = e.pos.x - p.pos.x;
        float dy = e.pos.y - p.pos.y;
        seen.push_back(
            { &e, std::sqrt(dx * dx + dy * dy), HostileToPlayer(e, p), ConvoyPartOf(snap, e.id) });
    }
    std::sort(seen.begin(), seen.end(),
              [](const Seen& a, const Seen& b) { return a.dist < b.dist; });

    // Hostiles first and in full: they are the reason to change plan.
    std::string hostiles;
    for (const Seen& s : seen)
        if (s.hostile)
            hostiles += Line(s, p, view.layout, snap.time) + "\n";
    if (!hostiles.empty())
        out += "HOSTILE\n" + hostiles;

    const size_t cap = detail == Detail::Full ? FULL_NEARBY : BRIEF_NEARBY;
    size_t       shown = 0, skipped = 0;
    std::string  nearby;
    for (const Seen& s : seen)
    {
        if (s.hostile)
            continue;  // already listed
        // ...and the convoy a job has the pilot escort (#430), however far it is.
        // ...and a field with a life, an event of the world (#617, #647): a pilot told of an
        // impact must be able to find what it left, however busy the system.
        bool anchor = s.e->kind == Proto::EntityKind::Station ||
                      s.e->kind == Proto::EntityKind::Gate || s.convoy != ConvoyPart::None ||
                      (s.e->kind == Proto::EntityKind::Field && !s.e->phase.empty());
        if (shown >= cap && !anchor)
        {
            skipped++;
            continue;
        }
        nearby += Line(s, p, view.layout, snap.time) + "\n";
        shown++;
    }
    if (!nearby.empty())
    {
        out += skipped > 0 ? Fmt("NEARBY (%d shown, %d further away not listed)\n", (int)shown,
                                 (int)skipped)
                           : "NEARBY\n";
        out += nearby;
    }

    // --- Station business ---------------------------------------------------
    if (p.docked && !snap.marketPrices.empty())
    {
        // What it pays / what it asks, and how many it holds (#343): what sell_cargo and buy
        // trade at, before standing, skill and the fee.
        std::string prices;
        const auto& types = AllResourceTypes();
        auto at = [](const std::vector<int>& v, size_t i) { return i < v.size() ? v[i] : 0; };
        for (size_t i = 0; i < types.size() && i < snap.marketPrices.size(); i++)
        {
            // An empty module row is listed only where the market makes the module (#572).
            if (Goods::Def(types[i]).IsModule() && at(snap.marketStock, i) <= 0 &&
                at(p.cargoByType, i) <= 0 && at(snap.marketMakes, i) <= 0)
                continue;
            prices += Fmt("%s%s %.1f/%.1f x%d", prices.empty() ? "" : ", ",
                          ResourceName(types[i]).c_str(), snap.marketPrices[i],
                          i < snap.marketAsk.size() ? snap.marketAsk[i] : 0.0f,
                          i < snap.marketStock.size() ? snap.marketStock[i] : 0);
        }
        // The fee is the system's holder's tax where a corporation holds it (#431 slice 5).
        float fee = (float)Goods::Rules().fee;
        if (view.galaxy != nullptr)
            for (const Proto::GalaxySystemStat& g : view.galaxy->systems)
                if (g.id == snap.systemId)
                    fee = g.FeeOr(fee);
        out +=
            Fmt("MARKET (bid/ask x stock; fee %g%% a trade) ", std::round(fee * 1000.0f) / 10.0f) +
            prices + "\n";
    }
    if (!snap.missionOffers.empty())
    {
        out += Fmt("OFFERS (%d at this station)\n", (int)snap.missionOffers.size());
        for (const Proto::MissionView& m : snap.missionOffers)
        {
            out += Fmt("  [%d] %s  %.0f cr", m.offerId, m.title.c_str(), m.rewardMoney);
            if (m.marketValue > 0.0)
                out += Fmt(" (goods sell for %.0f cr)", m.marketValue);
            if ((MissionType)m.type == MissionType::Delivery && m.targetCount > 0)
                out += Fmt(" (you carry %d %s)", m.targetCount,
                           ResourceName(ResourceType::FromIndex(m.resource)).c_str());
            out += "\n";
        }
    }

    // --- Standing business --------------------------------------------------
    if (!snap.missionActive.empty())
    {
        out += "MISSIONS\n";
        for (size_t i = 0; i < snap.missionActive.size(); i++)
        {
            const Proto::MissionView& m = snap.missionActive[i];
            const std::string         convoy = ConvoyStatus(m, "->");
            const bool                parcel = (MissionType)m.type == MissionType::Delivery;
            out += Fmt("  [%d] %s  %s%s%s%s\n", (int)i, m.title.c_str(),
                       parcel ? Fmt("carrying %d %s", m.targetCount,
                                    ResourceName(ResourceType::FromIndex(m.resource)).c_str())
                                    .c_str()
                              : Fmt("%d/%d", m.progress, m.targetCount).c_str(),
                       m.completable ? "  READY TO HAND IN" : "",
                       convoy.empty() ? "" : ("  convoy " + convoy).c_str(),
                       m.haulerId != 0 ? Fmt(" (hauler #%d)", m.haulerId).c_str() : "");
        }
    }

    // --- What just happened -------------------------------------------------
    const std::vector<Ev::Event>& told = view.events != nullptr ? *view.events : snap.events;
    if (!told.empty())
    {
        out += "EVENTS\n";
        // The kind is printed next to the prose deliberately: an agent should branch on the
        // kind, never parse the sentence. Showing both makes that obvious instead of implied.
        for (const Ev::Event& e : told)
            out += Fmt("  [%d] %-14s %s\n", e.seq, Ev::KindName(e.kind), e.text.c_str());
    }

    if (detail == Detail::Full)
    {
        out += Fmt("STANDING\n");
        for (FactionId f : Factions::All())
        {
            const size_t i = (size_t)f.Index();
            if (i >= p.reputation.size())
                break;
            double owed = i < p.bounty.size() ? p.bounty[i] : 0.0;
            out += Fmt("  %-16s %+.1f%s\n", FactionName(f).c_str(), p.reputation[i],
                       owed > 0.0 ? Fmt("  WANTED, bounty %.0f cr", owed).c_str() : "");
        }
    }

    return out;
}

}  // namespace Obs
