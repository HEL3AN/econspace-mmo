// What the client is told: the per-tick snapshot, the once-per-system layout and the
// galaxy overview. One translation unit of Simulation (#17).
//
// Nothing here decides anything -- it only translates authoritative state into wire
// messages. Keeping it apart is what makes a protocol change reviewable on its own.

#include "sim/Simulation.h"
#include "sim/ClientSession.h"

#include "core/World.h"
#include "entities/AsteroidField.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/Nebula.h"
#include "entities/NpcShip.h"
#include "entities/Planet.h"
#include "entities/Ship.h"
#include "entities/Star.h"
#include "entities/Station.h"
#include "entities/Structure.h"

#include <algorithm>
#include <cmath>
#include <set>

// World snapshot of a system for the client: each entity -> id/kind/position/size and
// (for NPCs) faction/role/heading/hull fraction. The player and shots are added by the client.
Proto::Snapshot Simulation::BuildSnapshot(const ClientSession& s, const std::string& systemId) const
{
    Proto::Snapshot snap;
    snap.systemId = systemId;
    snap.time = time_;
    auto it = systems_.find(systemId);
    if (it == systems_.end())
        return snap;

    for (const auto& e : it->second.entities)
    {
        // Anything that cannot move is already fully described by the layout the client
        // was sent on entry, so it is not described again here (#97). Planets orbit, so
        // they stay. What this costs is that a static object which changed mid-session is
        // invisible until the client re-enters the system -- which was already true of
        // its name and size, and is #38.
        // A satellite moves with its planet (#210), so it stays too, and a comet on its way
        // through the system (#617 slice 4).
        if (!e->GetOrbit() && !e->GetTrack())
            switch (e->GetKind())
            {
                case EntityKind::Star:
                case EntityKind::Station:
                case EntityKind::Field:
                case EntityKind::Gate:
                case EntityKind::Nebula:
                case EntityKind::Derelict:
                case EntityKind::Structure: continue;
                default: break;
            }

        // What this pilot has not found is not in the picture even as a moving point (#346): a
        // satellite is in every snapshot, so a hidden one must be left out of it here (#617).
        if ((e->GetOrbit() || e->GetTrack()) && HiddenFrom(s, it->second, *e))
            continue;

        Proto::EntitySnapshot es;
        es.id = e->GetId();
        es.pos = e->GetPosition();

        // Size and name are left out on purpose for anything the SystemLayout describes
        // (#16). A station's name and radius do not change, the client was told them on
        // entry, and re-sending them thirty times a second is the largest single thing
        // this message was spending its bytes on. Proto::CompleteFromLayout puts them
        // back on the receiving side, so nothing downstream knows the difference.
        const bool inLayout = e->GetKind() != EntityKind::Npc;
        if (!inLayout)
        {
            es.size = e->GetSize();
            es.name = e->GetName();
        }

        // The wire kind IS the world kind — one enum, so this is a copy, not a translation.
        // Only the extra per-kind fields need a case.
        es.kind = e->GetKind();
        switch (e->GetKind())
        {
            case EntityKind::Npc:
            {
                const NpcShip* n = static_cast<const NpcShip*>(e.get());
                es.faction = n->GetFaction();
                es.role = (int)n->GetRole();
                es.design = n->GetDesign();
                es.heading = n->GetHeading();
                es.vel = n->GetVelocity();
                es.hullFrac = n->GetMaxHull() > 0.0f ? n->GetHull() / n->GetMaxHull() : 0.0f;
                es.armourFrac =
                    n->GetMaxArmour() > 0.0f ? n->GetArmour() / n->GetMaxArmour() : 1.0f;
                // (an NPC has no shields: one combat model, but shields are a player's alone)
                if (n->GetCargoAmount() > 0)  // a hauler's hold (#343)
                {
                    es.cargo = n->GetCargo().Index();
                    es.cargoAmount = n->GetCargoAmount();
                }
                break;
            }
            // Station faction and field ore are in the layout too, and neither changes
            // while a client is in the system (#16, #38).
            case EntityKind::Station: break;
            case EntityKind::Field: break;
            default: break;
        }

        snap.entities.push_back(es);
    }

    // The system's market (#343), in AllResourceTypes order: to the hundredth of a credit and
    // the whole unit, so the coarse pass's slow drift does not resend it twenty times a second.
    const Market& market = it->second.market;
    for (ResourceType rt : AllResourceTypes())
    {
        snap.marketPrices.push_back((float)(std::round(market.Bid(rt) * 100.0) / 100.0));
        snap.marketAsk.push_back((float)(std::round(market.Ask(rt) * 100.0) / 100.0));
        snap.marketStock.push_back((int)market.Stock(rt));
        snap.marketTarget.push_back((int)std::lround(market.TargetOf(rt)));
        snap.marketMakes.push_back(it->second.profile.rates.MakesOrUses(rt) ? 1 : 0);
    }
    // What is left of each belt (#348), in whole units -- of the belts this pilot may see: a
    // hidden one's id would say it is there (#346).
    for (const auto& e : it->second.entities)
        if (e->GetKind() == EntityKind::Field && !HiddenFrom(s, it->second, *e))
        {
            const AsteroidField& f = static_cast<const AsteroidField&>(*e);
            snap.belts.push_back(
                { f.GetId(), (int)f.OreAt(time_), f.GetOreMax(), (int)f.CapAt(time_) });
        }

    // Physical view of the player's ship. Everything here is authoritative: the client
    // predicts its own movement between snapshots and is corrected by this.
    if (s.ship)
    {
        Proto::PlayerView& p = snap.player;
        p.pos = s.ship->GetPosition();
        p.vel = s.ship->GetVelocity();
        p.heading = s.ship->GetHeading();
        p.hull = s.ship->GetHull();
        p.maxHull = s.ship->GetMaxHull();
        p.shields = s.ship->GetShields();
        p.maxShields = s.ship->GetMaxShields();
        p.armour = s.ship->GetArmour();
        p.maxArmour = s.ship->GetMaxArmour();
        p.shieldWait = s.ship->GetShieldWait();
        p.energy = s.Mods().Energy();
        p.maxEnergy = s.Mods().Capacity();
        p.recharge = s.Mods().RechargeRate();
        p.ownedShips = s.ownedShips;
        p.shipIndex = s.currentShip;
        p.livery = s.livery;
        for (int hull : s.ownedShips)
        {
            p.shipDesigns.push_back(s.DesignOf(hull));
            const auto b = s.berths.find(hull);
            p.shipPlaces.push_back(b == s.berths.end() ? std::string()
                                                       : PlaceName(b->second.place));
            p.shipHere.push_back(
                hull == s.currentShip || (s.IsDocked() && ShipIsHere(s, hull)) ? 1 : 0);
        }
        for (const auto& [name, design] : s.designLibrary)
            p.library.push_back({ name, design });
        for (int hull : s.ownedShips)
            p.insured.push_back(s.CoverOf(hull));
        p.loss.seq = s.lastLoss.seq;
        p.loss.hull = s.lastLoss.hull;
        p.loss.system = s.lastLoss.system;
        p.loss.value = s.lastLoss.value;
        p.loss.paid = s.lastLoss.paid;
        p.loss.cargo = s.lastLoss.cargo;
        p.loss.wokeAt = s.lastLoss.wokeAt;
        p.scan = ScanViewOf(s);         // (#346)
        p.licence = LicenceViewFor(s);  // (#431 slice 6)
        p.cargoUsed = s.ship->GetCargoUsed();
        p.cargoCap = s.ship->GetCargoCapacity();
        p.oreCap = s.ship->GetOreCapacity();
        p.warpPhase = (int)s.ship->GetWarpPhase();
        p.warpAlign = s.ship->GetWarpAlignTimer();
        p.warpTarget = s.ship->GetWarpTarget();
        p.warpDrop = s.ship->GetWarpDrop();
        p.warpViaSet = s.ship->HasWarpVia();
        p.warpVia = s.ship->GetWarpVia();
        p.autopilot = s.ship->IsAutopilotOn();
        p.apTarget = s.ship->GetAutopilotTarget();
        p.apStop = s.ship->GetAutopilotStopDistance();
        const HoldMode hm = s.ship->GetHoldMode();
        p.holdMode = hm == HoldMode::Orbit    ? 1
                     : hm == HoldMode::Keep   ? 2
                     : hm == HoldMode::Follow ? 3
                                              : 0;
        p.holdTargetId = s.ship->GetHoldTargetId();
        p.holdRange = s.ship->GetHoldRange();
        p.docked = (s.dockedStationId != 0);
        p.dockedStationId = s.dockedStationId;
        p.stabilizer = s.ship->IsStabilizerOn();
        p.mining = s.ship->IsMiningOn();
        p.weaponOn = s.WeaponsOn();
        {
            // The module bar (#619 slice 3): what each slot is doing, from the runtime.
            const Ships::ModuleRuntime& mods = s.Mods();
            for (size_t i = 0; i < mods.Size(); ++i)
            {
                Proto::ModuleView v;
                v.id = mods.Spec(i).id;
                v.kind = (int)mods.Spec(i).kind;
                v.on = mods.Spec(i).mines ? p.mining : mods.State(i).on;
                v.group = mods.State(i).group;
                v.cycle = mods.Spec(i).cycle;
                v.left = mods.State(i).cycleLeft;
                v.why = Ships::WhyName(mods.State(i).why);
                v.energy = mods.Spec(i).energy;
                v.ammo = s.AmmoLeft(i);
                p.modules.push_back(std::move(v));
            }
        }
        // Targeting (#619): the locks, the active one flagged, and who is locking this ship.
        p.lockMax = s.ship->GetStats().locks;
        p.lockRange = s.ship->GetStats().lockRange;
        for (const Ships::Lock& l : s.locks)
            p.locks.push_back({ l.target, l.Progress(), l.held, l.target == s.activeLock });
        p.lockedBy = LockedByOf(s, it->second);
        p.orderKind = (int)s.order.kind;
        p.orderStatus = (int)s.orderStatus;
        p.orderId = s.orderId;
        p.orderDetail = s.orderDetail;
        for (ResourceType rt : AllResourceTypes())
            p.cargoByType.push_back(s.ship->GetCargoAmount(rt));
        // The storage docked at, when it is the pilot's side's (#438).
        if (const Structure* store = DockedStorage(s))
        {
            p.storageCap = store->GetStorageCapacity();
            p.storageUsed = store->GetStoredUsed();
            // Each division the pilot's role sees (#472 slice 5); Shared is also the plain
            // `storedByType`.
            for (const char* div : Corps::DIVISION_IDS)
            {
                if (!corps_.MayDivision(store->GetOwner(), s.accountName, div, "view"))
                    continue;
                const Inventory*    inv = store->Division(div);
                Proto::DivisionView v;
                v.id = div;
                v.name = corps_.Of(store->GetOwner()) != nullptr
                             ? corps_.DivisionLabel(store->GetOwner(), div)
                             : std::string("Storage");
                v.capacity = PooledCapacity(*store, inv != nullptr ? *inv : Inventory(),
                                            store->GetStorageCapacity());
                v.canPut = corps_.MayDivision(store->GetOwner(), s.accountName, div, "put");
                v.canTake = corps_.MayDivision(store->GetOwner(), s.accountName, div, "take");
                for (ResourceType rt : AllResourceTypes())
                    v.goods.push_back(inv != nullptr ? inv->Amount(rt) : 0);
                if (v.id == "shared")
                    p.storedByType = v.goods;
                p.divisions.push_back(std::move(v));
            }
        }

        // ...or, docked at an NPC station, the corporation's office there (#572): the same
        // divisions by the same role rules; locked, goods come out and none go in.
        std::string officeKey;
        if (p.divisions.empty())
            if (const Corps::Office* office = OfficeHere(s, &officeKey))
            {
                const Corps::Corp* corp = corps_.Of(s.accountName);
                const std::string  owner = "corp:" + corp->id;
                const int          units = WorldRules::OfficeRules().units;
                int                used = 0;
                for (const auto& d : office->goods)
                    used += d.second.Used();
                p.storageCap = units;
                p.storageUsed = used;
                for (const char* div : Corps::DIVISION_IDS)
                {
                    if (!corps_.MayDivision(owner, s.accountName, div, "view"))
                        continue;
                    const auto          at = office->goods.find(div);
                    const Inventory     none;
                    const Inventory&    inv = at != office->goods.end() ? at->second : none;
                    Proto::DivisionView v;
                    v.id = div;
                    v.name =
                        corps_.DivisionLabel(owner, div) + " in the office at " + office->station;
                    v.capacity = inv.Used() + std::max(0, units - used);
                    v.canPut = !OfficeLocked(*office) &&
                               corps_.MayDivision(owner, s.accountName, div, "put");
                    v.canTake = corps_.MayDivision(owner, s.accountName, div, "take");
                    for (ResourceType rt : AllResourceTypes())
                        v.goods.push_back(inv.Amount(rt));
                    if (v.id == "shared")
                        p.storedByType = v.goods;
                    p.divisions.push_back(std::move(v));
                }
            }

        p.hangar = HangarViewFor(s);  // the pilot's hangar at a station (#472)
        p.locked = LockedHangarsFor(s);
        if (s.assetsDue)  // asked for, once (#472 slice 9)
        {
            p.hasAssets = true;
            p.assets = AssetsFor(s);
            s.assetsDue = false;
        }
        if (s.offersDue)  // asked for, once (#473 slice 5)
        {
            p.hasOffers = true;
            p.offers = OffersFor(s);
            p.destinations = DestinationsFor(s);
            p.postingFee = WorldRules::ExchangeRules().postingFee;
            s.offersDue = false;
        }
        p.shipments = ShipmentsFor(s.accountName);
        p.trade = TradeViewFor(s);  // (#473)
        p.board = BoardFor(s);

        // Player account (server-authoritative, M4f): the client shows it as a mirror.
        p.money = s.account.GetMoney();
        for (FactionId f : Factions::All())
        {
            p.reputation.push_back(s.account.GetReputation(f));
            p.bounty.push_back(s.account.GetBounty(f));
        }
        p.securityStatus = s.account.GetSecurityStatus();  // (#431 slice 10)
        p.criminalLeft = s.account.CriminalLeft();
        p.safety = (int)s.account.GetSafety();  // (#651)
        p.skillXp = { (float)s.account.GetSkills().GetXp(SkillType::Piloting),
                      (float)s.account.GetSkills().GetXp(SkillType::Mining),
                      (float)s.account.GetSkills().GetXp(SkillType::Trading) };
    }

    // Missions (M4f-2): the board — only when docked, active ones — always. completable
    // is computed by the server (account/cargo/docking are authoritative).
    auto toView = [this, &s](const Mission& m)
    {
        Proto::MissionView v;
        v.type = (int)m.type;
        v.faction = m.faction;
        v.title = m.title;
        v.description = m.description;
        v.giverStationId = m.giverStationId;
        v.destStationId = m.destStationId;
        v.offerId = m.offerId;
        v.resource = m.resource.Index();
        v.targetCount = m.targetCount;
        v.progress = m.progress;
        v.rewardMoney = m.rewardMoney;
        v.rewardRep = m.rewardRep;
        v.marketValue = m.marketValue;
        v.completable = MissionCompletableNow(s, m);
        v.planId = m.planId;
        v.systemId = m.systemId;
        v.systemName = m.systemName;
        v.deadline = m.deadline;
        v.siteId = JobSiteId(s, m);
        v.siteName = JobSiteName(m);
        v.against = m.against;
        ConvoyView(s, m, v);
        return v;
    };
    if (s.IsDocked())
        for (const Mission& m : s.missions.Offers())
            snap.missionOffers.push_back(toView(m));
    for (const Mission& m : s.missions.Active())
        snap.missionActive.push_back(toView(m));

    // Other players standing in this system (#4). Their ships belong to sessions rather
    // than to the system, so they are appended here rather than found in the loop above.
    // The recipient is left out on purpose: the client predicts its own ship, and a proxy
    // of it would fight the prediction for the wheel.
    for (const auto& kv : sessions_)
    {
        const ClientSession& other = kv.second;
        if (other.id == s.id || !other.ship || other.systemId != systemId || other.IsDocked())
            continue;  // docked is not "in space": a station is cover from being seen
        // ...and so is a nebula (#341). It hid a ship from every NPC and from no player, so
        // the cover worked against everyone except the people a player most wants to hide from.
        if (InCover(other))
            continue;

        Proto::EntitySnapshot es;
        es.id = other.ship->GetId();
        es.kind = EntityKind::PlayerShip;
        es.pos = other.ship->GetPosition();
        es.heading = other.ship->GetHeading();
        es.vel = other.ship->GetVelocity();
        es.size = other.ship->GetSize();
        es.name = other.ship->GetName();
        es.design = other.ship->GetStats().design;  // what it is drawn as (#279 step 5)
        es.livery = other.livery;                   // and painted in (#516)
        es.hullFrac = other.ship->GetMaxHull() > 0.0f
                          ? other.ship->GetHull() / other.ship->GetMaxHull()
                          : 1.0f;
        es.armourFrac = other.ship->GetMaxArmour() > 0.0f
                            ? other.ship->GetArmour() / other.ship->GetMaxArmour()
                            : 1.0f;
        es.shieldFrac = other.ship->GetMaxShields() > 0.0f
                            ? other.ship->GetShields() / other.ship->GetMaxShields()
                            : 1.0f;
        // What the law says of them, for every pilot's instruments (#431 slice 10, #117).
        es.criminal = other.account.IsCriminal();
        es.securityStatus = other.account.GetSecurityStatus();
        snap.entities.push_back(es);
    }

    return snap;
}

std::set<int> Simulation::InterestOf(const ClientSession& s) const
{
    std::set<int> ids;
    if (s.selectedId != 0)
        ids.insert(s.selectedId);
    if (s.ship && s.ship->GetHoldTargetId() != 0)
        ids.insert(s.ship->GetHoldTargetId());  // prediction aims at it (#157)
    if (s.HasRunningOrder() && s.order.targetId != 0)
        ids.insert(s.order.targetId);
    if (s.dockedStationId != 0)
        ids.insert(s.dockedStationId);
    for (const Ships::Lock& l : s.locks)  // a lock is read in full, wherever it is (#619)
        ids.insert(l.target);
    // Promoting an id only changes how well a thing the snapshot carries is described: a ship
    // in cover is not in the snapshot at all, so selecting it does not bring it back (#341).
    return ids;
}

// One object of the static layer as the wire describes it. False for anything that is not
// in the layout at all -- an NPC, a player's ship. Shared by the whole layout and by a
// delta, so an object a delta announces is described exactly as a later layout would.
static bool DescribeStatic(const Entity& e, Proto::EntityLayout& el)
{
    el.id = e.GetId();
    el.pos = e.GetPosition();
    el.size = e.GetSize();
    el.color = e.GetColor();
    el.name = e.GetName();
    el.archetype = e.GetArchetype() != nullptr ? e.GetArchetype()->id : std::string();
    el.owner = e.GetOwner();

    // No `default:` on purpose, unlike the snapshot above. There the kind is copied
    // wholesale and the cases only add optional fields; here every kind has to be
    // decided in or out of the static layout, and a new one silently dropped would be
    // an entity the client never draws. Let the compiler ask the question.
    el.kind = e.GetKind();
    switch (e.GetKind())
    {
        case EntityKind::Star: el.subType = (int)static_cast<const Star&>(e).GetStarType(); break;
        case EntityKind::Planet:
        {
            const Planet& p = static_cast<const Planet&>(e);
            el.subType = (int)p.GetPlanetType();
            el.orbitRadius = p.GetOrbitRadius();
            el.resource = p.GetDeposit().Index();
            break;
        }
        case EntityKind::Station:
        {
            const Station& st = static_cast<const Station&>(e);
            el.faction = st.GetFaction();
            el.subType = (int)st.GetRole();
            break;
        }
        case EntityKind::Field:
        {
            const AsteroidField& f = static_cast<const AsteroidField&>(e);
            el.resource = f.GetResource().Index();
            // A field with a life says when it is gone (#617).
            if (f.HasLife())
            {
                el.expiresAt = f.EndsAt();
                el.completesAt = f.BornAt();  // when an omen arrives (#617 slice 4)
            }
            break;
        }
        case EntityKind::Gate:
            el.dest = static_cast<const JumpGate&>(e).GetDestination();
            // An unstable mouth's collapse (#342 S4): a time, so every client counts it down.
            el.expiresAt = static_cast<const JumpGate&>(e).GetClosesAt();
            break;
        case EntityKind::Nebula: break;
        case EntityKind::Derelict:
        {
            // The name and the state apart (#38): a client rebuilding the wreck sets it
            // searched itself, and the name it was given must not say so already.
            const Derelict& d = static_cast<const Derelict&>(e);
            el.name = d.GetBaseName();
            el.reward = d.GetReward();
            el.looted = d.IsLooted();
            if (d.GetCargoAmount() > 0)
                for (ResourceType rt : AllResourceTypes())
                    el.holds.push_back(d.Contents().Amount(rt));
            break;
        }
        case EntityKind::Structure:
        {
            // What it is or will be, and when: a client wears the site's look until then and
            // needs no word from the server when the moment passes (#39).
            const Structure& t = static_cast<const Structure&>(e);
            el.archetype = t.GetBuilds();
            el.startedAt = t.IsBuilding() ? t.GetStartedAt() : 0.0;
            el.completesAt = t.GetCompletesAt();
            el.expiresAt = t.GetExpiresAt();
            el.blueprint = t.GetBlueprintId();
            el.grewFrom = t.GetGrewFrom();  // (#438)
            el.damage = t.GetDamageSet();
            el.damagedAt = t.GetDamagedAt();
            el.mends = t.Mends();
            el.defence = t.GetDefence();       // (#340)
            el.licence = (int)t.GetLicence();  // (#431 slice 6)
            el.licenceUntil = t.GetLicenceUntil();
            break;
        }
        case EntityKind::Npc:         // dynamic: created by the client from the snapshot
        case EntityKind::PlayerShip:  // never a world entity
        case EntityKind::Unknown: return false;
    }
    return true;
}

Proto::SystemLayout Simulation::BuildLayout(const std::string& systemId) const
{
    Proto::SystemLayout lay;
    lay.systemId = systemId;
    auto it = systems_.find(systemId);
    if (it == systems_.end())
        return lay;

    lay.rev = it->second.layoutRev;
    for (const auto& e : it->second.entities)
    {
        Proto::EntityLayout el;
        if (DescribeStatic(*e, el))
        {
            el.ownerName = OwnerName(el.owner);
            lay.entities.push_back(std::move(el));
        }
    }
    return lay;
}

Proto::SystemLayout Simulation::BuildLayoutFor(const ClientSession& s,
                                               const std::string&   systemId) const
{
    Proto::SystemLayout lay = BuildLayout(systemId);
    Proto::LayoutDelta  cut;
    cut.systemId = systemId;
    cut.added = std::move(lay.entities);
    ForSession(s, cut);
    lay.entities = std::move(cut.added);
    return lay;
}

void Simulation::ForSession(const ClientSession& s, Proto::LayoutDelta& d) const
{
    // What a pilot has not found is not theirs to be told about (#346): its arrival or a
    // change to it is left out. A removal of something they never had is nothing to them.
    const SystemState* st = SystemById(d.systemId);
    if (st == nullptr)
        return;
    std::set<int> hidden;
    for (const auto& e : st->entities)
        if (HiddenFrom(s, *st, *e))
            hidden.insert(e->GetId());
    if (hidden.empty())
        return;
    auto cut = [&](std::vector<Proto::EntityLayout>& v)
    {
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Proto::EntityLayout& el)
                               { return hidden.count(el.id) != 0; }),
                v.end());
    };
    cut(d.added);
    cut(d.changed);
}

std::vector<std::pair<int, Proto::LayoutDelta>> Simulation::TakeRevealDeltas()
{
    std::vector<std::pair<int, Proto::LayoutDelta>> out;
    for (auto& kv : sessions_)
    {
        ClientSession& s = kv.second;
        if (s.revealPending.empty())
            continue;
        std::vector<int> ids;
        ids.swap(s.revealPending);
        SystemState* st = SystemOf(s);
        if (st == nullptr)
            continue;
        Proto::LayoutDelta d;
        d.systemId = st->id;
        for (const auto& e : st->entities)
            if (std::find(ids.begin(), ids.end(), e->GetId()) != ids.end())
            {
                Proto::EntityLayout el;
                if (DescribeStatic(*e, el))
                {
                    el.ownerName = OwnerName(el.owner);
                    d.added.push_back(std::move(el));
                }
            }
        if (d.added.empty())
            continue;  // gone, or another system's: a layout sent since has it right
        // A revision of its own, so the pilot's mirror takes it; whatever changes next is
        // newer still, for everyone.
        d.rev = ++st->layoutRev;
        out.emplace_back(s.id, std::move(d));
    }
    return out;
}

std::vector<Proto::LayoutDelta> Simulation::TakeLayoutDeltas()
{
    std::vector<Proto::LayoutDelta> out;
    for (auto& kv : systems_)
    {
        SystemState& st = kv.second;
        if (st.pendingAdded.empty() && st.pendingChanged.empty() && st.pendingRemoved.empty())
            continue;

        Proto::LayoutDelta d;
        d.systemId = kv.first;
        d.rev = st.layoutRev;
        // Described as they are now, not as they were when the change was recorded: two
        // changes to one object since the last delta are one entry, and an object added and
        // removed again in between is only a removal.
        for (const auto& e : st.entities)
        {
            const int  id = e->GetId();
            const bool added = st.pendingAdded.count(id) > 0;
            if (!added && st.pendingChanged.count(id) == 0)
                continue;
            Proto::EntityLayout el;
            if (DescribeStatic(*e, el))
            {
                el.ownerName = OwnerName(el.owner);
                (added ? d.added : d.changed).push_back(std::move(el));
            }
        }
        d.removed.assign(st.pendingRemoved.begin(), st.pendingRemoved.end());

        st.pendingAdded.clear();
        st.pendingChanged.clear();
        st.pendingRemoved.clear();
        out.push_back(std::move(d));
    }
    return out;
}

Proto::GalaxyState Simulation::GalaxyStats() const
{
    Proto::GalaxyState gs;
    for (const auto& kv : systems_)
    {
        const SystemAggregate&  a = kv.second.agg;
        Proto::GalaxySystemStat g;
        g.id = kv.first;
        g.security = a.security;
        // Counted, never recounted (#341): RecountAgg writes the aggregate, and the next
        // maintenance pass reads a fall in it as ships lost. Recounting here once a second
        // while anyone was connected ate those losses, so a galaxy behaved differently when
        // somebody was watching it.
        g.pirates = IsHot(kv.second) ? LivePirates(kv.second) : (int)(a.pirates + 0.5f);
        g.prosperity = a.prosperity;
        g.controller = a.controller;
        g.claimed = a.claimed;
        // Its holder corporation, and the tax it set (#431 slice 5).
        if (const Corps::Corp* c = a.holderCorp.empty() ? nullptr : corps_.Find(a.holderCorp))
        {
            g.holder = c->id;
            g.holderTicker = c->ticker;
            g.holderName = c->name;
            g.fee = (float)FeeRateIn(kv.second);
        }
        // What building here takes (#509): whose leave, and the rent a week.
        if (const std::string h = LicenceHolder(kv.second); !h.empty())
        {
            g.licenceBy = HolderName(h);
            g.licenceRent = LicenceRent(kv.second);
        }
        gs.systems.push_back(std::move(g));
    }
    gs.events = events_;
    return gs;
}
