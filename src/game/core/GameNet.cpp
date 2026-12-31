// Game — the client's mirror of server state.
//
// Everything that turns what arrives on the wire into something drawable: snapshots and
// layouts in, proxy entities and a reconciled prediction out. The client owns no
// authoritative state, so this is the whole of what it knows about the world.
//
// Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "sim/InventoryList.h"
#include "sim/MissionList.h"
#include "core/Archetype.h"
#include "sim/PlayerStep.h"

#include "core/World.h"
#include "core/WorldLoader.h"
#include "entities/Star.h"
#include "entities/Planet.h"
#include "entities/Station.h"
#include "entities/AsteroidField.h"
#include "entities/NpcShip.h"
#include "entities/Nebula.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/Structure.h"
#include "economy/Resource.h"
#include "ui/Button.h"
#include "ui/Theme.h"
#include "ui/UiTheme.h"
#include "ui/Window.h"
#include "render/Textures.h"
#include "raymath.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <string>
#include <algorithm>
#include <fstream>
#include <set>

// Wait for a hand-in to leave the active list. A refusal leaves it unchanged,
// so allow a retry after five seconds of fresh server snapshots. A stalled
// connection cannot release the guard. Accept uses a stable number and only
// needs protection from a double click.
bool Game::MissionPending() const
{
    return missionRequestTime_ >= 0.0 &&
           snapshot_.time - missionRequestTime_ < (handInRequested_ >= 0 ? 5.0 : 0.5);
}

void Game::BuildNetworkBeams()
{
    beams_.clear();
    for (const FireEvent& f : snapshot_.fires)
    {
        // Relative to the one looking, which is what may colour the world: your own fire and
        // fire at you. Everyone else's is one colour, not their faction's (#117).
        Color c = f.fromPlayer       ? SKYBLUE
                  : f.targetIsPlayer ? ORANGE
                                     : Fade(Color{ 255, 220, 170, 255 }, 0.7f);
        beams_.push_back({ f.from, f.to, c, f.quality });
    }
}

// Network: credit sales revenue from the server's acknowledgements (tradeAcks). The server
// authoritatively computed the gross revenue (price slippage); the client applies account
// effects: trade-skill and reputation multipliers, XP, reputation gain with the faction.
void Game::ApplyTradeAcks(const Proto::Snapshot& s)
{
    // M4f: the account is server-authoritative — the server already credited the revenue to
    // account_, the client only shows the result (money is updated by the account mirror from the
    // snapshot).
    for (const Proto::TradeAck& a : s.tradeAcks)
    {
        const std::string good = ResourceName(ResourceType::FromIndex(a.type));
        if (a.sold > 0)
            FlashMessage(TextFormat(
                "Sold %s  +%.0f cr",
                InventoryList::Units(ResourceType::FromIndex(a.type), a.sold).c_str(), a.revenue));
        if (a.bought > 0)
        {
            // Cut short by the money, the hold or the stock: say which (#650).
            std::string cut;
            if (askedBuy_.type == a.type && askedBuy_.amount > a.bought &&
                askedBuy_.amount < 100000)
            {
                const ResourceType              type = ResourceType::FromIndex(a.type);
                const auto                      here = InventoryList::Reachable(s.player);
                const InventoryList::Container* into =
                    InventoryList::Find(here, askedBuy_.where.empty() ? "hold" : askedBuy_.where);
                const std::string why =
                    InventoryList::BuyShortReason(s, type, into != nullptr ? into->Room(type) : 0);
                cut = TextFormat(" of %d", askedBuy_.amount);
                if (!why.empty())
                    cut += " (" + why + ")";
            }
            askedBuy_ = {};
            FlashMessage(TextFormat("Bought %d %s%s  -%.0f cr", a.bought, good.c_str(), cut.c_str(),
                                    a.cost));
        }
    }
}

// The proxy for an entity the server has told us about, or nullptr.
Entity* Game::FindEntityById(int id) const
{
    if (id == 0)
        return nullptr;
    for (const auto& e : clientWorld_)
        if (e->GetId() == id)
            return e.get();
    return nullptr;
}

// Builds the active-system snapshot: the world is built by the server (Simulation::BuildSnapshot),
// the player state is added by the client (the player ship is still on the client, until M4f).
// Client: receives a new system's layout — remembers the static descriptions by id and
// resets the proxies (they'll be rebuilt from the new layout + snapshot).
void Game::ApplyLayout(const Proto::SystemLayout& lay)
{
    if (layout_.systemId != lay.systemId)
        contextMenu_.Close();  // a point in the old system has no meaning in the new one
    layout_.Reset(lay);
    clientWorld_.clear();
    interpolation_.Clear();  // another system's interpolation history isn't needed

    // Everything that pointed into the old system dies with clientWorld_. selected_ and
    // the station/field pointers must be dropped in the same breath, or they dangle and
    // are dereferenced on the very next frame (HandleInput reads selected_->GetId()).
    selected_ = nullptr;
    nearbyStation_ = nullptr;
    miningBeamField_ = nullptr;
    flashes_.clear();
    dockedStation_ = nullptr;  // the snapshot re-establishes docking if we are docked
    beams_.clear();

    // The view belongs to the old system's coordinates: re-center the radar, and snap the
    // camera once the new position arrives instead of sliding across the gap.
    radarInit_ = false;
    radarFrame_ = -1;
    radarDragging_ = false;
    radarBlips_.clear();
    sensorPicture_ = {};
    cameraSnap_ = true;
}

// Client: the system we are in changed while we were in it (#38). The layout takes the
// change, and every proxy it touches is rebuilt from the new description at once -- a
// removed one simply is not. The raw pointers into the old proxies are re-pointed by id in
// the same breath, as ApplyLayout clears them all, or they would dangle on the next frame.
void Game::ApplyLayoutDelta(const Proto::LayoutDelta& d)
{
    if (!layout_.Apply(d))
        return;  // another system's, or already in the layout we were sent

    std::set<int> touched(d.removed.begin(), d.removed.end());
    for (const Proto::EntityLayout& el : d.changed)
        touched.insert(el.id);
    for (const Proto::EntityLayout& el : d.added)
        touched.insert(el.id);  // a client that had it from a layout rebuilds it as described

    // An omen that has landed (#617 slice 3): the proxy about to be replaced was arriving, and
    // what replaces it is not. The moment is a flash where it stood.
    for (const Proto::EntityLayout& el : d.changed)
    {
        if (el.kind != Proto::EntityKind::Field)
            continue;
        const Entity*    old = FindEntityById(el.id);
        const Archetype* now = Archetypes::Find(el.archetype);
        if (old != nullptr && old->GetArchetype() != nullptr && now != nullptr &&
            old->GetArchetype()->phase == "arriving" && !now->phase.empty() &&
            now->phase != "arriving")
            flashes_.push_back({ old->GetPosition(), el.size, GetTime() });
    }

    // Held by id across the rebuild: a wreck searched by somebody else is no reason to lose
    // the target you were flying to.
    auto      idOf = [](const Entity* e) { return e != nullptr ? e->GetId() : 0; };
    const int selectedId = idOf(selected_);
    const int nearbyId = idOf(nearbyStation_);
    const int dockedId = idOf(dockedStation_);
    const int miningId = idOf(miningBeamField_);

    clientWorld_.erase(std::remove_if(clientWorld_.begin(), clientWorld_.end(),
                                      [&touched](const std::unique_ptr<Entity>& e)
                                      { return touched.count(e->GetId()) > 0; }),
                       clientWorld_.end());
    for (int id : touched)
    {
        auto it = layout_.byId.find(id);
        if (it == layout_.byId.end())
            continue;  // removed
        if (std::unique_ptr<Entity> p = MakeProxyFromLayout(it->second))
            clientWorld_.push_back(std::move(p));
    }

    // The last snapshot was completed against the old layout. Brought up to date as well,
    // or the reconcile that runs before the next one would put a removed object back and
    // drop an added one for a frame.
    snapshot_.entities.erase(
        std::remove_if(snapshot_.entities.begin(), snapshot_.entities.end(),
                       [this, &touched](const Proto::EntitySnapshot& e)
                       { return touched.count(e.id) > 0 && layout_.byId.count(e.id) == 0; }),
        snapshot_.entities.end());
    Proto::CompleteFromLayout(snapshot_, layout_.byId);

    selected_ = FindEntityById(selectedId);
    nearbyStation_ = StationById(nearbyId);
    Entity* field = FindEntityById(miningId);
    miningBeamField_ = field != nullptr && field->GetKind() == EntityKind::Field
                           ? static_cast<AsteroidField*>(field)
                           : nullptr;
    dockedStation_ = StationById(dockedId);
    if (dockedId != 0 && dockedStation_ == nullptr)
        mode_ = GameMode::Flying;  // the station is gone; the snapshot says the same

    for (const Proto::EntityLayout& el : d.added)
        if (!el.owner.empty())
            FlashMessage(TextFormat("%s built %s", OwnerLabel(el).c_str(), el.name.c_str()));
}

void Game::BuildClientSnapshot()
{
    // Client side: parse incoming transport messages by type. Layout
    // (entering a system) is applied immediately; several snapshots may arrive — for rendering
    // we take the last (intermediate ones are stale), but one-shot trade acks are applied from
    // EACH (they must not be lost when discarding intermediate snapshots).
    std::string     msg;
    bool            gotSnap = false;
    Proto::Snapshot incoming;
    while (clientLink_->Poll(msg))
    {
        // A version mismatch would otherwise be invisible: every Decode* rejects the
        // message, the client keeps rendering the last snapshot, and the game looks
        // frozen for no stated reason. Say it once, plainly.
        int ver = Proto::MessageVersion(msg);
        if (ver != Proto::PROTO_VERSION)
        {
            if (!protocolMismatchReported_)
            {
                protocolMismatchReported_ = true;
                TraceLog(LOG_ERROR, "Protocol mismatch: server speaks v%d, this client v%d", ver,
                         Proto::PROTO_VERSION);
                FlashMessage(TextFormat("Server protocol v%d, client v%d: update needed", ver,
                                        Proto::PROTO_VERSION));
            }
            continue;
        }

        std::string type = Proto::MessageType(msg);
        if (type != "bye")
            heardFromServer_ = true;
        if (type == "starts")
        {
            Proto::Starts st;
            if (Proto::DecodeStarts(msg, st))
            {
                starts_ = std::move(st);
                choosingStart_ = true;
                if (!autoStart_.empty())
                    ChooseStart(autoStart_ == "random" ? std::string() : autoStart_);
            }
        }
        else if (type == "factions")
        {
            // The server's faction registry (#342 S5): a region's natives are known by name
            // from here on, before anything names them.
            Proto::FactionList f;
            if (Proto::DecodeFactions(msg, f))
                Proto::ApplyFactions(f);
        }
        else if (type == "universe")
        {
            // The galaxy index (#206): replaced whole, because it is sent whole -- at login
            // and again whenever the server's index changes.
            WorldLoader::Universe u;
            if (Proto::DecodeUniverse(msg, u))
            {
                // The first observation can add a gate after the map opened at login.
                // Fit it too, until the pilot has moved or zoomed the map (#708).
                if (galaxyFitSize_.x > 0.0f && (u.systems.size() != universe_.systems.size() ||
                                                u.links.size() != universe_.links.size()))
                {
                    galaxyInit_ = false;
                    galaxyPan_.Cancel();
                }
                universe_ = std::move(u);
            }
        }
        else if (type == "layout")
        {
            Proto::SystemLayout lay;
            if (Proto::DecodeLayout(msg, lay))
                ApplyLayout(lay);
        }
        else if (type == "ldelta")
        {
            Proto::LayoutDelta d;
            if (Proto::DecodeLayoutDelta(msg, d))
                ApplyLayoutDelta(d);
        }
        else if (type == "galaxy")
        {
            Proto::DecodeGalaxy(msg, galaxyState_);  // per-system stats for the map
        }
        else if (type == "design")
        {
            // A design a player made (#279 fitting), sent before any snapshot that names
            // it: from here on it is drawn and derived like a stock one.
            Proto::DesignDef def;
            std::string      why;
            if (!Proto::DecodeDesignDef(msg, def))
                TraceLog(LOG_WARNING, "A design definition from the server did not read");
            else if (!Archetypes::AddDesign(def.design, why))
                TraceLog(LOG_WARNING, "Design %s from the server: %s", def.design.id.c_str(),
                         why.c_str());
            else
                TraceLog(LOG_INFO, "Design %s (a refitted %s) is known now", def.design.id.c_str(),
                         def.design.name.c_str());
        }
        else if (type == "chat")
        {
            // Lines heard (#347): local, private, the operator's, or why one was not sent.
            Proto::ChatLines c;
            if (Proto::DecodeChatLines(msg, c))
                for (const Proto::ChatLine& l : c.lines)
                    AddChatLine(l);
        }
        else if (type == "corpview")
        {
            // This pilot's corporation and the invites waiting for them (#347).
            Proto::CorpView v;
            if (Proto::DecodeCorpView(msg, v))
                ReceiveCorpView(std::move(v));
        }
        else if (type == "members")
        {
            // Who is in the local channel. Another system is another channel: the log says
            // where it now is, and what follows is what was said there (#347).
            Proto::ChatMembers m;
            if (Proto::DecodeChatMembers(msg, m))
            {
                if (m.system != chatMembers_.system)
                {
                    std::string name = m.system;
                    for (const WorldLoader::SystemInfo& si : universe_.systems)
                        if (si.id == m.system)
                            name = si.name;
                    ChatNotice("Local: " + name);
                }
                chatMembers_ = std::move(m);
            }
        }
        else if (type == "bye")
        {
            // Said out loud rather than left as a silent disconnect: being displaced from
            // your own account looks exactly like a crash otherwise (#105).
            Proto::Bye b;
            if (Proto::DecodeBye(msg, b) && endReason_.empty())
            {
                // Shown until closed, not flashed: the connection ends right behind it (#400).
                endTitle_ =
                    heardFromServer_ ? "Disconnected by the server" : "Could not join the server";
                endReason_ =
                    b.reason.empty() ? std::string("The server ended the session.") : b.reason;
                if (!heardFromServer_)  // the login's answer: say whose, as main() does
                    endReason_ = "Logging in as " + pilotName_ + ": " + endReason_;
            }
            continue;
        }
        else if (type == "snap")
        {
            // A delta rebuilt onto the state it names (#349): from here on it is whole.
            Proto::Snapshot s;
            if (!snapIn_.Decode(msg, s))
                continue;
            // The static half of each entity is not on the wire; it is in the layout we
            // were sent on entry (#16).
            Proto::CompleteFromLayout(s, layout_.byId);
            if (s.player.hasAssets)  // the answer to a request for the assets view (#472)
            {
                assets_ = s.player.assets;
                assetsHeard_ = true;
            }
            // Fees, accessible assets and courier routes are specific to the current dock.
            if (offersStation_ != s.player.dockedStationId)
            {
                offersStation_ = s.player.dockedStationId;
                offers_.clear();
                destinations_.clear();
                postingFee_ = 0.0;
                offersHeard_ = false;
                offersAsked_ = -1000.0;
            }
            if (s.player.hasOffers &&
                s.player.docked)  // the answer to a deal action "list" (#473 slice 5)
            {
                offers_ = s.player.offers;
                destinations_ = s.player.destinations;
                postingFee_ = s.player.postingFee;
                offersHeard_ = true;
            }
            ApplyTradeAcks(s);                   // say what was sold; the money is the server's
            for (const Ev::Event& e : s.events)  // server journal (#29)
                FlashMessage(e.text);
            // Every snapshot is a sample of where things were, so every one goes into the
            // interpolation buffer -- including the ones that arrived in the same frame as a
            // newer one and are otherwise dropped. Each is stamped with the server's time,
            // not the time it happened to arrive: arrivals bunch and stretch with the
            // network, and interpolating by them made everything nearby speed up and slow
            // down -- a smoothed hitch every couple of seconds.
            interpolation_.Add(s.time, s.entities);
            incoming = std::move(s);
            gotSnap = true;
        }
    }
    if (gotSnap)
    {
        // What the next delta is based on: once per frame, however many arrived.
        clientLink_->Send(Proto::EncodeAck({ snapIn_.Latest() }));
        // The board is shared. Only a change to this pilot's active work can
        // advance the guide. A vanished offer may have gone to somebody else.
        const bool  teaching = Goal::Shown(Ui::GoalSetting(), Ui::GoalLearned());
        const auto& old = snapshot_.missionActive;
        if (old.size() != incoming.missionActive.size())
        {
            const bool paid = MissionList::HandInPaid(snapshot_, incoming, handInRequested_);
            ++missionRevision_;
            if (activeMission_ >= 0 && activeMission_ < (int)old.size())
                activeMission_ =
                    std::max(0, MissionList::ActiveIndex(incoming, old[activeMission_]));
            if (handInRequested_ >= 0 && handInRequested_ < (int)old.size())
                handInRequested_ =
                    paid ? -1 : MissionList::ActiveIndex(incoming, old[handInRequested_]);
            if (paid && Ui::GoalLearned() < Goal::LEARNED_AFTER)
            {
                Ui::SetGoalLearned(Ui::GoalLearned() + 1);
                SaveSettings();
            }
            if (teaching && snapshot_.player.docked && incoming.player.docked &&
                snapshot_.player.dockedStationId == incoming.player.dockedStationId)
            {
                if (snapshot_.missionActive.empty())
                {
                    missionsTab_ = 0;
                    activeMission_ = 0;
                }
                else if (paid && incoming.missionActive.empty() && !incoming.missionOffers.empty())
                {
                    missionsTab_ = 1;
                    missionOffer_ = 0;
                }
            }
        }
        snapshot_ = std::move(incoming);
        if (!MissionPending())
            handInRequested_ = -1;
        // The map's itinerary follows the ship: a hop made, a waypoint passed, the order's
        // word on how it goes (#432). Written only when it changed.
        if (navigation_.Observe(snapshot_, universe_, NavigationMass()))
            SaveNavigation();
        worldClock_.Observe(snapshot_.time, GetTime());
        // The snapshots for drawing everything but the own ship "in the past" (Interpolation):
        // in server time order, half a second of them.
        interpolation_.Settle();
    }

    Proto::PlayerView& p = snapshot_.player;
    // A ship lost since the last one shown (#344): the notice says what went and what paid.
    if (p.loss.seq > lossSeen_)
    {
        CancelKeyEdit();
        lossSeen_ = p.loss.seq;
        desk_.Reveal(WIN_LOSS);
    }
    {
        // RECONCILIATION (Gambetta), in core/Prediction.h: drop what the snapshot acks,
        // reset the ship to the server's state and hull, replay the unacked inputs on top.
        prediction_.Reconcile(*playerShip_, p, [this] { return HoldTarget(); });
        // Weapon state is server-owned; the local flag is only an optimistic echo of the
        // toggle we sent, corrected here the same way the ship's position is.
        weaponOn_ = p.weaponOn;
        // The palette's pick (#516) and the pilot's paint (#552) -- or, while the painter is
        // being drawn on, what it would look like: a preview the server never hears of.
        playerShip_->SetLivery(GetTime() - paintPreviewAt_ < 0.25 ? paintPreview_ : p.livery);

        // The account is a MIRROR of the server (M4f): money/reputation/wanted/skills arrive in
        // the snapshot, the client only displays them (mutations moved to the server via
        // commands/Step).
        player_.SetMoney(p.money);
        for (FactionId f : Factions::All())
        {
            const size_t i = (size_t)f.Index();
            player_.SetReputation(f, i < p.reputation.size() ? p.reputation[i] : 0.0f);
            player_.SetBounty(f, i < p.bounty.size() ? p.bounty[i] : 0.0);
        }
        player_.SetSecurityStatus(p.securityStatus);  // under the law (#431 slice 10)
        player_.SetCriminalLeft(p.criminalLeft);
        if (p.skillXp.size() >= 3)
        {
            player_.GetSkills().SetXp(SkillType::Piloting, p.skillXp[0]);
            player_.GetSkills().SetXp(SkillType::Mining, p.skillXp[1]);
            player_.GetSkills().SetXp(SkillType::Trading, p.skillXp[2]);
        }

        // Missions are a MIRROR of the server (M4f-2): the board/active ones arrive in the
        // snapshot, the client only displays them (accept/turn in — via commands).
        auto toMission = [](const Proto::MissionView& v)
        {
            Mission m;
            m.type = (MissionType)v.type;
            m.faction = v.faction;
            m.title = v.title;
            m.description = v.description;
            m.giverStationId = v.giverStationId;
            m.destStationId = v.destStationId;
            m.resource = ResourceType::FromIndex(v.resource);
            m.targetCount = v.targetCount;
            m.progress = v.progress;
            m.rewardMoney = v.rewardMoney;
            m.rewardRep = v.rewardRep;
            m.marketValue = v.marketValue;
            m.completable = v.completable;
            return m;
        };
        std::vector<Mission> offers, active;
        for (const Proto::MissionView& v : snapshot_.missionOffers)
            offers.push_back(toMission(v));
        for (const Proto::MissionView& v : snapshot_.missionActive)
            active.push_back(toMission(v));
        missions_.SetMirror(std::move(offers), std::move(active));

        // Server-authoritative docking: enter/leave station mode by snapshot.
        // We take the station from the proxy by id (at docking time the client was in flight, so a
        // proxy exists). No flash of our own: the server's journal already says "Docked at X",
        // and saying it here as well showed it twice (#227).
        if (p.docked && mode_ == GameMode::Flying)
        {
            // ...or a player's structure (#433, #438): docked all the same, with no station
            // behind the windows -- the station window shows the structure and its storage.
            Station*      s = StationById(p.dockedStationId);
            const Entity* at = s != nullptr ? s : FindEntityById(p.dockedStationId);
            if (at != nullptr && (s != nullptr || at->GetKind() == EntityKind::Structure))
            {
                mode_ = GameMode::Docked;
                dockedStation_ = s;
                // The station's windows come back as they were left (#297); its own window
                // always, because it is where undocking is. The missions window opens on
                // what there is to do here: a mission to hand in, or the board's offers.
                openBeforeDock_.clear();
                for (const int h : desk_.Layout().Order())
                    if (desk_.Layout().IsOpen(h) && desk_.Layout().Available(h) &&
                        desk_.Layout().Spec(h).layer == Ui::Layer::Panels)
                        openBeforeDock_.push_back(desk_.Layout().Spec(h).id);
                desk_.SetOpen(WIN_STATION, true);
                missionOffer_ = 0;
                const auto& active = snapshot_.missionActive;
                const auto  done = std::find_if(active.begin(), active.end(),
                                                [](const auto& m) { return m.completable; });
                const bool  ready = done != active.end();
                if (ready)
                    activeMission_ = (int)(done - active.begin());
                if (ready || !snapshot_.missionOffers.empty())
                {
                    stationBoard_ = !desk_.IsOpen(WIN_MISSIONS);
                    missionsTab_ = ready ? 0 : 1;
                    desk_.SetOpen(WIN_MISSIONS, true);
                    missionsForward_ = true;  // in front of its stack, next frame (Run)
                }
                hangarSel_ = -1;  // the hull being flown, until another is chosen
            }
        }
        else if (!p.docked && mode_ == GameMode::Docked)
        {
            mode_ = GameMode::Flying;
            dockedStation_ = nullptr;
            missionsTab_ = 0;  // the board was the station's
        }
    }
}

// Builds an engine proxy entity from a static layout description (star/
// planet/station/field/gate/nebula/derelict). The position is refined by the snapshot.
std::unique_ptr<Entity> Game::MakeProxyFromLayout(const Proto::EntityLayout& el)
{
    std::unique_ptr<Entity> e;
    switch (el.kind)
    {
        case Proto::EntityKind::Star:
            e = std::make_unique<Star>(el.pos, el.size, (StarType)el.subType);
            break;
        case Proto::EntityKind::Planet:
        {
            auto p = std::make_unique<Planet>(el.orbitRadius, 0.0f, 0.0f, el.size, el.color,
                                              ResourceType::FromIndex(el.resource),
                                              (PlanetType)el.subType);
            p->SetName(el.name);  // the server's name for it (#259)
            e = std::move(p);
            break;
        }
        case Proto::EntityKind::Station:
            e = std::make_unique<Station>(el.pos, el.size, el.name, el.faction,
                                          (StationRole)el.subType);
            break;
        case Proto::EntityKind::Field:
            e = std::make_unique<AsteroidField>(el.pos, el.size, el.name,
                                                ResourceType::FromIndex(el.resource), 1000);
            break;
        case Proto::EntityKind::Gate:
        {
            auto g = std::make_unique<JumpGate>(el.pos, el.size, el.name, el.dest);
            g->SetClosesAt(el.expiresAt);  // an unstable mouth's collapse (#342 S4)
            e = std::move(g);
            break;
        }
        case Proto::EntityKind::Nebula:
            e = std::make_unique<Nebula>(el.pos, el.size, el.name);
            break;
        case Proto::EntityKind::Derelict:
        {
            auto d = std::make_unique<Derelict>(el.pos, el.size, el.name, el.reward);
            if (el.looted)
                d->SetLooted();  // dimmer, and no longer offering to be investigated (#38)
            e = std::move(d);
            break;
        }
        case Proto::EntityKind::Structure:
        {
            // Built as what it will be, then dressed as a site until its moment (#39). The
            // server says when that moment passed with a delta; the look follows it.
            auto t = std::make_unique<Structure>(el.pos, el.size, el.name, el.archetype);
            t->StartBuilding(el.startedAt, el.completesAt);
            t->SetExpiresAt(el.expiresAt);
            t->SetBlueprint(el.blueprint);
            t->SetGrewFrom(el.grewFrom);
            t->SetDamage(el.damage, el.damagedAt);
            t->SetMends(el.mends, el.damagedAt);
            t->SetDefence(el.defence);
            e = std::move(t);
            break;
        }
        default: return nullptr;
    }
    if (e)
    {
        e->SetId(el.id);
        e->SetPosition(el.pos);
        e->SetOwner(el.owner);
        // The archetype the server built it as (#195), which may not be its kind's usual
        // one: a leviathan among the derelicts (#142, #211). Without this the client would
        // draw every rare find as the ordinary thing of its kind.
        if (el.kind != Proto::EntityKind::Structure && !el.archetype.empty() &&
            e->GetArchetype() != nullptr && e->GetArchetype()->id != el.archetype)
        {
            const Archetype* a = Archetypes::Find(el.archetype);
            if (a != nullptr && a->kind == e->GetKind())
                e->SetArchetype(el.archetype);
        }
    }
    return e;
}

bool Game::ScenePose(const Interpolation::Bracket& around, int id, Interpolation::Pose& pose) const
{
    if (Interpolation::PoseOf(around, id, pose))
        return true;
    // A newly created object may only be in the fresh snapshot.
    for (const Proto::EntitySnapshot& e : snapshot_.entities)
        if (e.id == id)
        {
            pose.pos = e.pos;
            pose.heading = e.heading;
            return true;
        }
    return false;
}

// Reconciles the client's proxy world from the received data: statics are built from the layout
// (by id), dynamics (NPCs) from the snapshot fields; vanished ones are removed. Positions of
// non-own entities: ENTITY INTERPOLATION -- drawn "in the past", interpolating between two
// buffered snapshots, which is what lets the server describe the world twenty times a
// second instead of sixty (#16). The world comes entirely from the network; there is no
// local simulation to peek into.
void Game::ReconcileClientWorld()
{
    // 1) Presence: create new proxies from the latest snapshot. Single-player we set the
    // position right away (the local snapshot is fresh every frame — no interpolation needed).
    for (const Proto::EntitySnapshot& es : snapshot_.entities)
    {
        Entity* proxy = nullptr;
        for (auto& e : clientWorld_)
            if (e->GetId() == es.id)
            {
                proxy = e.get();
                break;
            }

        if (proxy == nullptr)
        {
            std::unique_ptr<Entity> p;
            if (es.kind == Proto::EntityKind::PlayerShip)
            {
                // Another player (#4). A Ship rather than an NpcShip, so it describes
                // itself with the player glyph and carries the pilot's name; it is the hull
                // the snapshot says it flies (#279 step 5), which is what it looks like --
                // everything else drawn about it comes from the snapshot.
                ShipStats stats = GetShipCatalog()[0].stats;
                StatsOfDesign(es.design, stats);
                auto other = std::make_unique<Ship>(es.pos, stats);
                other->SetHeading(es.heading);
                other->SetHull(es.hullFrac * other->GetMaxHull());
                other->SetArmour(es.armourFrac * other->GetMaxArmour());
                other->SetPilotName(es.name);
                other->SetLivery(es.livery);
                p = std::move(other);
            }
            else if (es.kind == Proto::EntityKind::Npc)
            {
                // NPC — snapshot dynamics: built from faction, role and the design the
                // server says it flies (#279), hull for the indicator.
                auto n = std::make_unique<NpcShip>(es.pos, es.faction, (NpcRole)es.role,
                                                   std::vector<Vector2>{}, es.design);
                n->SetHeading(es.heading);
                n->SetHull(es.hullFrac * n->GetMaxHull());
                n->SetArmour(es.armourFrac * n->GetMaxArmour());
                p = std::move(n);
            }
            else
            {
                // Statics — from the system layout by id.
                auto itl = layout_.byId.find(es.id);
                if (itl != layout_.byId.end())
                    p = MakeProxyFromLayout(itl->second);
            }
            if (!p)
                continue;
            p->SetId(es.id);
            p->SetPosition(es.pos);
            clientWorld_.push_back(std::move(p));
            proxy = clientWorld_.back().get();
        }

        // Damage is not only a number in the target panel: the glyph dims with the hull
        // (#35). Refreshing it every snapshot rather than only at creation is what makes
        // a fight visible -- otherwise a ship stays as bright as it was when it appeared.
        if (proxy->GetKind() == EntityKind::Npc)
        {
            NpcShip* n = static_cast<NpcShip*>(proxy);
            n->SetHull(es.hullFrac * n->GetMaxHull());
            n->SetArmour(es.armourFrac * n->GetMaxArmour());
        }
        else if (proxy->GetKind() == EntityKind::PlayerShip)
        {
            Ship* sh = static_cast<Ship*>(proxy);
            // A pilot who switched hulls in view is another shape from now on.
            ShipStats stats;
            if (sh->GetStats().design != es.design && StatsOfDesign(es.design, stats))
                sh->Refit(stats);
            sh->SetHull(es.hullFrac * sh->GetMaxHull());
            sh->SetLivery(es.livery);
            sh->SetArmour(es.armourFrac * sh->GetMaxArmour());
        }
        // ...and a belt pales as it is worked out (#348), by what the server says is left.
        else if (proxy->GetKind() == EntityKind::Field && es.oreMax > 0)
        {
            AsteroidField* f = static_cast<AsteroidField*>(proxy);
            f->SetOre((double)es.oreLeft / es.oreMax * f->GetOreMax());
        }
    }

    // 2) Positions of non-own entities are taken "from the past", interpolating between two
    // buffer snapshots around renderTime. Smooths out snapshot jitter (the own
    // ship runs on prediction — it's not in clientWorld_).
    {
        const Interpolation::Bracket around = SceneAt(worldClock_.Now(GetTime()));
        for (auto& e : clientWorld_)
        {
            Interpolation::Pose pose;
            if (!ScenePose(around, e->GetId(), pose))
                continue;
            e->SetPosition(pose.pos);
            if (e->GetKind() == EntityKind::Npc)
                static_cast<NpcShip*>(e.get())->SetHeading(pose.heading);
            else if (e->GetKind() == EntityKind::PlayerShip)
                static_cast<Ship*>(e.get())->SetHeading(pose.heading);  // other players turn too
        }
        // What a field's composition lies along (#617 slice 3, 4): an impact's debris runs along
        // the orbit it is on, across the line from the nearest planet; a comet's tail points
        // away from the nearest star, the light it is made to stream from. Nothing about this
        // is sent; both ends know where the bodies are.
        for (auto& e : clientWorld_)
        {
            if (e->GetKind() != EntityKind::Field || e->GetArchetype() == nullptr ||
                e->GetArchetype()->phase.empty())
                continue;
            const bool    star = e->GetArchetype()->facing == "star";
            const Entity* nearest = nullptr;
            float         best = 0.0f;
            for (const auto& p : clientWorld_)
            {
                if (p->GetKind() != (star ? EntityKind::Star : EntityKind::Planet))
                    continue;
                const float dx = p->GetPosition().x - e->GetPosition().x;
                const float dy = p->GetPosition().y - e->GetPosition().y;
                const float d = dx * dx + dy * dy;
                if (nearest == nullptr || d < best)
                {
                    nearest = p.get();
                    best = d;
                }
            }
            if (nearest == nullptr)
                continue;
            const float toward = std::atan2(nearest->GetPosition().y - e->GetPosition().y,
                                            nearest->GetPosition().x - e->GetPosition().x);
            // A comet's head looks at the star (+x), so its tail trails away; an arc lies across
            // the line to its planet.
            static_cast<AsteroidField*>(e.get())->SetHeading(
                star ? toward : toward + 3.1415927f - 1.5707963f);
        }
    }

    // 3) Remove proxies not present in the latest snapshot (the object vanished/was destroyed).
    // If the selected target vanished — clear the selection (otherwise selected_ would dangle on
    // a freed proxy: the ring would be drawn from dead memory, and cmd_.targetId too).
    clientWorld_.erase(std::remove_if(clientWorld_.begin(), clientWorld_.end(),
                                      [this](const std::unique_ptr<Entity>& e)
                                      {
                                          for (const auto& es : snapshot_.entities)
                                              if (es.id == e->GetId())
                                                  return false;
                                          if (selected_ == e.get())
                                              selected_ = nullptr;
                                          return true;
                                      }),
                       clientWorld_.end());
}

// Station by stable id (missions store an id, not a pointer). Searches the same place
// as FindEntityById: the clientWorld_ proxies built from the server's layout.

// What this account owns, as the server last said (#5). Not remembered locally: a client
// that kept its own list would keep showing a ship the server refused to sell it.
bool Game::OwnsShip(int catalogIndex) const
{
    for (int i : snapshot_.player.ownedShips)
        if (i == catalogIndex)
            return true;
    return catalogIndex == 0;  // before the first snapshot, only the starter
}

// See Game.h: the position of whatever the ship is holding station on, from this client's
// own proxies. The server answers the same question from the live entity, and the two
// differ by the render delay -- deliberately, and only for a control loop that cannot see
// the difference (#157).
//
// The velocity, which a follow flies (#298), is the difference between the two newest
// snapshots that have the object: what the server said it did, rather than a derivative of
// the interpolation, which is piecewise and steps at every snapshot.
const Sim::HoldTarget* Game::HoldTarget() const
{
    if (!playerShip_ || playerShip_->GetHoldMode() == HoldMode::None)
        return nullptr;
    const int id = playerShip_->GetHoldTargetId();
    if (id == 0)
        return nullptr;
    for (const auto& e : clientWorld_)
        if (e->GetId() == id)
        {
            holdTarget_.pos = e->GetPosition();
            holdTarget_.vel = interpolation_.VelocityOf(id);
            return &holdTarget_;
        }
    return nullptr;
}
