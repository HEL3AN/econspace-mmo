#pragma once

#include "raylib.h"
#include "core/Faction.h"
#include "core/ShipDesign.h"
#include "core/WorldLoader.h"  // Universe, the galaxy index
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <variant>
#include "entities/Defence.h"
#include "entities/EntityKind.h"
#include "sim/Events.h"
#include "sim/Exchange.h"
#include "sim/Orders.h"
#include "sim/SystemState.h"  // FireEvent

#include <string>
#include <vector>

// Client<->server protocol (track M, M4). The CLIENT sends `Command` (player
// intents), the SERVER returns `Snapshot` (view of the player's system). JSON
// serialization (readable, debuggable; can switch to binary later). Types are
// render-independent: role/kind stored as numbers, no protocol dependency on game classes.
namespace Proto
{

// The most systems a route order may name to pass through on its way (#432).
inline constexpr size_t ROUTE_WAYPOINTS_MAX = 32;

// Wire format version. Bump it whenever a message changes in a way an older build would
// misread — a renamed or repurposed field, a changed unit, a changed meaning.
//
// Every message carries it and every Decode* rejects anything else. That check is the
// whole point: per-field decoding is deliberately permissive (`value(key, default)`), so
// without it a client built against an older protocol would silently receive defaults
// instead of an error, and the failure would surface much later as a ship that does not
// move or an account that reads zero.
inline constexpr int PROTO_VERSION =
    104;  // 104: a hello's `invite`, the code that claims a name on the allowlist the first time;
          // 103: a delivery's `res`
          // and `tc` are the parcel it carries in the hold (reserved, as a job's goods are); 102:
          // the safety level (#651): the verb `safety` and a PlayerView's `safety`; 101: the answer
          // to a deal action `list` also carries `dests`, the stations a courier contract may be
          // sent to ("Station, System"), and `postfee`, what posting costs (#648); 100: energy and
          // ammunition (#619 slice 4): a PlayerView's `en` (capacitor), `maxEn`, `rch` (refill
          // rate) and `shw` (seconds the shield waits after a hit), and a module's energy cost and
          // shots left; 99: the first ten minutes (#649): a StartOption's `about`, what to choose a
          // start by, and a MissionView's `mv`, what a goods job's goods would sell for where it is
          // handed in; 98: ships and structures in a bundle (#473 slice 5): a bundle carries
          // `ships` and `structs`, a trade side and a contract describe each (`as`, `gas`: title,
          // lines and what would stop it), the deal action `list` asks for what a pilot may put in
          // and the player view's `offers` answers, once; 97: a field with a life carries, as the
          // layout's `completesAt`, the moment it is born
          // -- an omen's arrival -- and a comet is in every snapshot like a satellite (#617 slice
          // 4); 96: the module bar (#619): the verb `module` (switch a slot or a weapon group,
          // regroup a slot) and a PlayerView's `mods`, each active module's on, group, cycle and
          // why it idles; 95: a scanner line of a field carries what it is made of, its richness
          // and its stage
          // (#617 slice 3);
          // 94: courier contracts (#473 slice 4): `board` carries `kind`, `dest` and `collateral`,
          // and a DealView the courier's fields, the covered share and the NPC quote;
          // 93: a client's frame-time report (#363): the message `perf`, new; nothing else changed;
          // 92: range and tracking (#619): an entity's `v` (velocity) and a shot's `q` (how well it
          // hit), which the target card's hit figure and the beams are drawn from;
          // 91: exchange contracts (#473): the action `board` (post, accept, cancel) and a
          // PlayerView's `board`, the contracts a pilot may take here or has posted;
          // 90: lock before fire (#619) -- the verbs `lock`, `unlock`, `active` and `fire` replace
          // the command's `tWeap`; the player view carries `locks`, `lockMax` and `lockedBy`, and
          // an entity its `sh` (shield fraction); 89: a belt line of the snapshot carries what the
          // field can hold now (#617); 88: a direct trade between two docked pilots (#473): the
          // action `deal` and a PlayerView's `trade`, each side's bundle as the server describes
          // it; 87: a ship is named by its id (#356) -- `ship` of the buy, switch and insure verbs
          // and the view's `ships` and `ship` -- the hull's stock design, `<design>#<n>` for the
          // n-th more, never a catalog index; 86: one-shot verbs leave the per-tick Command for
          // their own message, an Action
          // (#354): `act` with a `verb` tag, applied in order with the commands and never a tick;
          // 85: a CorpView lists the corporation's `offices` at NPC stations (#572);
          // 84: the player view carries `oreCap`, the ore hold inside the hold (#572, slice 12);
          // 83: a livery is a spec (#552): an id, or `id/` and a pilot's paint;
          // 82: each market line carries a fifth number, whether the market makes or uses the
          // good, so an empty module row is listed only where a yard could fill it (#572);
          // 81: ships are told apart by a key (#572): `ships`, `ship`, `insure` and the switch
          // command name a ship's key -- its hull's catalog index, plus 1000 for each earlier
          // ship of that hull -- so an account may own several of a kind; `buy` names a hull;
          // 80: the market carries each good's target stock (a fourth number a line), so a client
          // quotes several modules by the server's own price curve (#572);
          // 79: a mission may be a raid job (#345): MissionType::Raid;
          // 78: a mission may be a survey job (#345): MissionType::Survey, a plan's job like the
          // rest;
          // 77: a corporation's enemy list (#466) -- a CorpAct "enemy" (name: a faction or a
          // corporation's ticker; value: add or remove), and a CorpView's `enemies`;
          // 76: modules are goods (#472 slice 10) -- the goods registry has ten more entries, every
          // per-good vector is wider, and a refit draws on the hangar, the hold and the market;
          // 75: a PlayerView's shipments travel as `freight`: they were written as `ship`, the
          // flown hull's key, and a delivery on its way made the client fly the starter (#554);
          // 74: armour, a layer between shields and hull (#464, slice 8) -- a PlayerView's armour
          // and maxArmour, an entity's armourFrac, and every hit is made of damage types; also
          // covers the liveries of #544 (an entity's and a player's `livery`) and the region style
          // of #545 (a galaxy system's `fits`), which landed without a bump;
          // 73: the NPC delivery service brings goods from any hangar elsewhere (#472 slice 11) --
          // a LockedHangarView is every hangar elsewhere, with its quote, `hostile` when the
          // faction refuses the pilot;
          // 72: the assets view is sent on request (#472 slice 9) -- a Command's requestAssets and
          // a PlayerView's assets, once; 71: ships have places (#472 slice 8) -- a PlayerView says
          // where each owned hull is and whether it can be switched to from here; 70: capacities
          // and what is held are in volume (#472 slice 7) -- a hold, a storage, a hangar and a can
          // count the room goods take, not their units; 69: goods can be had out of a hangar at a
          // station that refuses the pilot, by NPC delivery (#472 slice 6) -- a Command's
          // deliverFrom, a PlayerView's locked hangars and shipments in transit; 68: a
          // corporation's storage has divisions and its members a hangar each (#472 slice 5)
          // -- a PlayerView lists the divisions its role sees, a CorpAct "division" renames one
          // or moves a right, and a move names "storage:stock" or "storage:command";
          // 67: a licence is bought where it is granted (#509) -- a LicenceView says where and
          // whether the pilot is docked there, the galaxy statistics say whose licence building
          // in a system takes and its rent, and a CorpView lists the licences of a pilot in no
          // corporation too;
          // 66: a corporation's treasury can be paid into and out of (#509) -- a CorpAct
          // "deposit" and "withdraw" (value: credits), and a CorpView carries the treasury's
          // ledger;
          // 65: a wreck holds every good, and a pilot can jettison into a can (#472) -- an
          // EntityLayout's and an EntitySnapshot's holds replace a wreck's one cargo;
          // 64: a Command's nameSystem may name any system by `nameSystemId`, not only the one the
          // ship is in, and the galaxy index marks a name that is its people's (#513);
          // 63: personal hangars at NPC stations (#472) -- a container "hangar", a PlayerView's
          // hangar, a Command's rentHangar, and where a sale takes from and a purchase goes;
          // 62: one verb moves goods between containers (#472) -- a Command's move names where
          // from, where to, the good and how many;
          // 61: a mission offer carries its number, and a Command's acceptOffer names that
          // number rather than a place on the board (#425); and structure ownership (#468) -- a
          // layout object's owner may be a corporation, "corp:<id>", and carries `ownerName`,
          // the owner as a player reads it; a CorpAct "transfer" (value: a structure's id,
          // system, pilot or ticker) hands one over and "take" (value, system) takes an
          // abandoned one; and charts sold to a faction (#346, #431 slice 16) -- a command sells
          // what the pilot has of a system, and the galaxy statistics carry, docked at a
          // faction's station, what it would pay for each;
          // 60: a patrol's threshold and allow-list (#431 slice 12, #186) -- a CorpAct "patrol"
          // may carry them, and a CorpView's patrols show them;
          // 59: a corporation's own patrols (#431 slice 12) -- a CorpAct "patrol" names a
          // system, ships, a design and an engagement mode, a CorpView carries the patrols, and
          // an NPC's role may be a corporation's guard (NpcRole 5);
          // 58: drift marks (#431 slice 15) -- a system of the index says whether its region
          // drifted away (cut off, or a chart of the archive's, by an id no system has), and its
          // observed layer whether it is outdated, seen before the region came back renamed;
          // 57: a player structure's storage (#438) -- a command stores and takes goods, the
          // player's snapshot carries the storage docked at, and a structure's layout the tiers
          // it grew through;
          // 56: security is bought (#431 slice 11) -- a CorpAct "police" names a system and a
          // budget, and a CorpView carries the police budget of each system the corporation
          // holds;
          // 55: a system of the index carries what the pilot last saw standing there and when,
          // and whether that is live (#431 slice 14);
          // 54: licences (#431 slice 6) -- a command buys one, a structure's layout says whether
          // it stands licensed, unpaid or trespassing, the player's snapshot what building here
          // takes, and a CorpView the corporation's licences;
          // 53: a system's `found` is only a pilot who came before any faction, its `name` may
          // be its natives' or its first charter's, and the map says "charted by" (#431 slice
          // 2): the same fields, meaning less and more than an older client takes them for;
          // 52: a galaxy stat says whether the recipient's corporation's front is open there
          // (#431 slice 8);
          // 51: PvP under the law (#431 slice 10): another pilot's ship says whether they are
          // flagged a criminal and their security status, and the player their own status and
          // what is left of their flag;
          // 50: a structure's layout carries when its damage was set and whether it mends, and
          // its damage mends on the clock at its blueprint tier's rate (#431 slice 7);
          // 49: influence and claims (#431 slice 5) -- a galaxy stat names the corporation that
          // holds the system and the fee its markets take, a CorpAct carries a policy's value
          // (tax, docking), and a CorpView the treasury, the policies and the systems held;
          // 48: the index and the galaxy map are each pilot's own (#431): what they and their
          // corporation have charted, beside the public charts, and a system says whose
          // charts it is on (`known`) and which faction charted it (`chartedBy`);
          // 47: a route order carries its waypoints and a preference -- shortest, safer or less
          // secure -- in place of avoid-danger, and the index marks an unstable mouth's link
          // with when it closes and the mass it lets by (#432);
          // 46: an escort job carries its convoy -- where it is, where it goes next, its hauler and
          // escorts when they are in the recipient's system, and whether the pilot has been with
          // it (#430);
          // 45: a hello carries the client's build and a hash of each shared data file, and the
          // server refuses a mismatch (#400);
          // 44: a siege's job for the besieging side (#407) -- a mission of a new type, and
          // a siege's job of either side names the faction it is against; 43: corporations (#347)
          // -- a CorpAct from a client, a CorpView to each member and invitee, a corp channel in
          // ChatSay and ChatLine, each local pilot's ticker in ChatMembers, and a director reads a
          // member's allow-list; 42: a mission may be a short market's contract (#343, #407), with
          // its system and deadline; 40 and 41 were reserved for corporations and siege jobs, which
          // landed as 43 and 44, and never shipped; 39: roaming holes and the scanner (#342 S9,
          // #346) -- a scan in a command, the scanner and the system's signatures in the player's
          // snapshot, a hidden object in a pilot's layout only once their scan resolved it, and a
          // link of the index may be a hole with its tail; 38: NPC haulers (#343)
          // -- a ship's cargo in the snapshot, a wreck's in its layout; what is left of each belt
          // (#348) in the snapshot; 37: chat -- a ChatSay from a client, ChatLines and ChatMembers
          // from the server (#347); 36: reserved for the haulers and never shipped; 35: a lost ship
          // is lost -- insurance in a command, each hull's cover and the last loss in the player's
          // snapshot, and death wakes the pilot docked at home (#344); 34: a mission may be a
          // faction plan's job (#345), with its plan, system, deadline and site; 33: goods from
          // data/goods.json (#343) -- cargo and the market by its order, the market a bid, an ask
          // and a stock per good, a buy in a command and in its acknowledgement; 32: the named
          // design library -- save, apply, rename and delete in a command, the library in the
          // player's snapshot (#279 fitting, step 3); 31: the server's faction registry, sent
          // before anything names one of its factions
          // (#342 S5, #355); 30: a snapshot is numbered and may be a delta against one the client
          // acknowledged with an Ack; entities are quantised integers, and beyond the area of
          // interest they are coarse and refreshed once a second; missions are part of the delta
          // (#349);
          // 29: a gate's expiresAt is when an unstable wormhole mouth collapses (#342 S4); 28: a
          // structure's allow-list is in its owner's layout only; anyone else's has its mode and
          // threshold with the lists empty (#340); 27: a structure's rules of engagement, set by a
          // command and carried in its layout; whether a system is claimed, in the galaxy stats
          // (#340); 26: a refit, the whole fit asked for in a command (#279 fitting); 25: a login
          // may be answered with the starts to choose from, and a ship exists only once one is
          // chosen
          // (#342 S2); 24: a ship flies a design of its own, filed by a hash of its content; a
          // DesignDef tells a client what one is before any snapshot names it (#279 fitting); 23: a
          // faction is named by its string id, never by index (#355); 22: a snapshot without
          // missions means they are unchanged, and a command leaves out every field at its default
          // (#341); 21: the build order, with its blueprint and name (#39); 20: reserved for
          // #279's design ids, which landed as 24; 19: player hulls are designs -- a hull index
          // means derived stats, and another player's ship carries its design (#279 step 5); 18:
          // an NPC's ship design (#279); 17: dismantling, a structure's blueprint and damage, the
          // attack order (#39); 16: follow (nav 5, hold 3) and hold orders (#298); 15: structures
          // and deploying them (#39); 14: layout revisions and LayoutDelta (#38)

// --- Command: client -> server, every tick ---
// The first thing a client says, before any command: who it is (#3).
//
// Until it arrives the server has a socket and no player. It cannot invent one: with
// several clients connected there is no such thing as "the account", and the progress a
// returning player expects is stored under a name. A name is not proof of identity --
// authentication is a separate problem, and this is the hook it will hang on.
struct Hello
{
    std::string account;  // [A-Za-z0-9_-], 1..32 characters; the server rejects the rest
    // Which build this is and what it read (#400): Version::NUMBER, and Compat::DataHashes of
    // the client's data/. The server lets in only its own build reading the same data.
    std::string                        build;
    std::map<std::string, std::string> data;
    // The invite code the server's admin sent with this name: asked for only when the name has
    // none yet (a new account), never for one that exists. Empty is not sending one.
    std::string invite;
};

// The server ending a session on purpose, and saying why (#105).
//
// Until this existed the only way to refuse anyone was to drop the socket, which the
// client cannot tell apart from a crash, a cable, or a server that fell over. A player
// displaced from their own account deserves to be told that is what happened rather than
// left guessing -- and refusing a login for any other reason (#106) needs the same
// channel.
// The server's half of the handshake (#106): a nonce for this connection, and the salt
// the account's secret is stored under. `isNew` says there is no such account yet, in
// which case the salt is a fresh one and this login creates it.
struct Challenge
{
    std::string nonce;
    std::string salt;
    bool        isNew = false;
};

// The client's answer: proof that it knows the secret, good for this nonce only.
//
// `stored` is sent on registration and never again. It is the one moment the value a
// server keeps crosses the wire, which is a real weakness of doing this without transport
// encryption -- and the alternative, sending the secret itself on every login, is worse.
struct Auth
{
    std::string proof;
    std::string stored;
};

struct Bye
{
    std::string reason;  // shown to the player as-is; short, and in plain words
};

// Where a pilot may begin (#342 S2). Sent after a login when the account has no place in
// this galaxy -- a new account, or one whose system is gone -- and before anything else:
// until the client answers with ChooseStart the player has no ship, and the server sends
// no index, layout or snapshot.
struct StartOption
{
    std::string system;   // the system id to answer with
    std::string name;     // what it is called
    std::string station;  // where you arrive: the heart's trade hub
    std::string owner;    // whose space it is, a faction id
    // What to choose by, in a line or two of plain words made from the world's own numbers
    // (HostRules::StartAbout): how safe it is, how open, what is near, what its people are like.
    std::string about;
};
struct Starts
{
    std::vector<StartOption> options;
    // The server deals starts itself: the client may only ask for one at random.
    bool randomOnly = false;
};
// The answer: a system from the list, or empty for "any of them" -- the server's pick.
struct ChooseStart
{
    std::string system;
};

// One tick of the pilot's hands (#354): what the ship is told to do this tick, sent sixty
// times a second and stepped by Sim::StepPlayerShip on both sides. It carries only what that
// step reads -- the held axes, the toggles the prediction applies, the fire target and the
// navigation mode. Everything a pilot asks for once -- dock, sell, an order, a refit -- is an
// `Action`, which is not a tick of anything.
struct Command
{
    int seq = 0;  // input number (for client prediction/reconciliation, M4e)
    // Held control axes.
    bool  thrust = false;
    float turn = 0.0f;
    bool  brake = false;
    // Edge toggles, applied by the step (the stabilizer and mining on both sides, the weapon
    // on the server only).
    bool toggleStabilizer = false;
    bool toggleMining = false;
    // What the pilot has selected, every tick (0 -- none): the server tells them of it in full,
    // wherever it is (#349). It arms nothing: fire is `Act::Fire` at a lock (#619).
    int targetId = 0;
    // Navigation order. Modes 1 and 2 are one-shot -- fly there, or warp there, and stop.
    // Modes 3 to 5 are standing: hold station on an object until released, which is what
    // flying a fight or waiting at a gate actually is (#157).
    //   0 none, 1 autopilot, 2 warp, 3 orbit, 4 keep at range, 5 follow (keep the range
    //   and match the target's velocity, #298)
    int     navMode = 0;
    Vector2 navTarget = { 0.0f, 0.0f };
    float   navStopDist = 0.0f;
    // A warp's bend point, if it has one: around a body rather than through it (#160).
    // Chosen by whoever orders the warp, so both sides fly the same two legs.
    bool    navViaSet = false;
    Vector2 navVia = { 0.0f, 0.0f };
    // For the standing modes: what to hold station on, and at what distance. An id rather
    // than a point, because the point of it is to follow something that moves.
    int   navHoldId = 0;
    float navRange = 0.0f;
};

// --- Action: client -> server, once (#354) ---
//
// A verb a pilot asks for once: dock, trade, refit, order, deploy. The server checks it, does
// it or says why not in the journal, and nothing about it is predicted -- so it is not a tick
// and carries no sequence number. Actions and commands travel one stream and are applied in
// the order they arrive, which is the whole acknowledgement: a command sent after an action
// is acknowledged only after the action has been applied (econagent's confirm relies on it).
//
// A verb is a small struct of its own and `Action` is their variant, so a new one adds a
// struct, an encoder line, a decoder line and a case in Simulation::ApplyAction -- and nothing
// to the 60 Hz message.
namespace Act
{
struct Dock
{
};
struct Undock
{
};
// F1's money: refused, with a Notice, on a server not in dev mode (#341).
struct DebugMoney
{
};
// Name a system as its discoverer (#145), from anywhere (#513): `systemId` says which, and
// empty means the one the ship is in.
struct NameSystem
{
    std::string name;
    std::string systemId;
};
// Buy, or renew, the licence to build in the system the ship is in (#431 slice 6).
struct BuyLicence
{
};
// Sell the faction docked at what the pilot has charted of a system, by id (#346, #431 slice
// 16); "*" sells everything it would pay for.
struct SellChart
{
    std::string what;
};
// Refit the ship being flown to this whole fit, at a shipyard (#279).
struct Refit
{
    std::vector<Ships::FitLine> lines;
};
// The named design library (#279 step 3): each by the name the player gave it.
struct SaveDesign
{
    std::string                 name;
    std::vector<Ships::FitLine> lines;
};
struct ApplyDesign
{
    std::string name;
};
struct RenameDesign
{
    std::string name;
    std::string to;
};
struct DeleteDesign
{
    std::string name;
};
// Paint the pilot's ships in a livery of the palette (#516): a livery id from materials.json
// marked `palette`, or such an id with a pilot's own paint (core/Paint.h, #552). Art, never
// allegiance (#117).
struct SetLivery
{
    std::string livery;
};
// Move goods from one container to another where the ship is (#472), as InventoryList names
// them: "hold", "storage". `type` is a ResourceType as int.
struct Move
{
    std::string from;
    std::string to;
    int         type = -1;
    int         amount = 0;
};
// Docked: sell from the hold, or a station hangar named by `from` (empty -- the hold).
struct Sell
{
    int         type = -1;  // ResourceType as int
    int         amount = 0;
    std::string from;
};
// Docked: buy as much as the stock, the hold and the money allow (#343), into `to`.
struct Buy
{
    int         type = -1;
    int         amount = 0;
    std::string to;
};
// Docked: rent so many units of hangar on top of the free ones (#472).
struct RentHangar
{
    int amount = 0;
};
// Send the assets view with the next snapshot (#472 slice 9).
struct RequestAssets
{
};
// Have a hangar kept at a station that now refuses them brought to where the pilot is docked
// (#472 slice 6): `from` is its key as a LockedHangarView gives it; `type` -1 is all of it.
struct Deliver
{
    std::string from;
    int         type = -1;
    int         amount = 0;  // 0 -- all
};
// Docked: switch to a ship the account owns, buy one, insure one. All three name a ship by
// its key (#572).
struct SwitchShip
{
    int ship = 0;
};
struct BuyShip
{
    int ship = 0;
};
struct InsureShip
{
    int ship = 0;
};
// Docked: pay off the bounty with a faction, by its id.
struct PayBounty
{
    std::string faction;
};
// Docked: take a mission offer by its number (#425), or hand in an active one by index.
struct AcceptOffer
{
    int offer = 0;
};
struct CompleteMission
{
    int mission = 0;
};
// A standing order (#26, #72): the pilot's intent, which the server validates and runs.
// Docked, only an undock can run.
struct GiveOrder
{
    Orders::Order order;
};
// Drop whatever order is running.
struct AbortOrder
{
};
// In space: jump through a gate, loot a derelict, start a pass of the scanner (#346), lay down
// a site (#39), take one's own structure apart, set its rules of engagement (#340).
struct Jump
{
    int gateId = 0;
};
struct Loot
{
    int id = 0;
};
struct Scan
{
};
struct Deploy
{
    std::string blueprint;
    Vector2     at = { 0.0f, 0.0f };
    std::string name;  // empty -- the blueprint's own
};
struct Dismantle
{
    int id = 0;
};
struct SetDefence
{
    int     id = 0;
    Defence defence;
};
// A direct trade with another pilot docked at the same station (#473): `action` is "open"
// (with the named pilot; both opening toward each other starts it), "put" or "withdraw" (this
// bundle, in or out of the pilot's side of it), "confirm" (at the revision `rev` it was seen
// at) or "cancel". Any change by either side un-confirms both.
// An exchange contract at the station docked at (#473): `action` is "post" (a giving bundle
// held until someone docked here takes it for the asking bundle, `days` of world time, `to`
// open when empty, else a pilot's name or a corporation's ticker; `corp`: as the pilot's
// corporation, from its office and treasury), "accept" (contract `id`; `corp`: for the
// corporation, from and into its office and treasury) or "cancel" (contract `id`, from anywhere).
struct Board
{
    std::string      action;
    int              id = 0;
    Exchange::Bundle giving, asking;
    std::string      to;
    int              days = 0;
    bool             corp = false;
    // Courier (#473 slice 4): kind "courier" posts `giving.goods` to carry to `dest` (a station's
    // "Station, System"), `giving.credits` being the reward and `collateral` what the courier
    // must put up. Actions: post, accept, cancel, deliver, service (send it by the NPC service).
    std::string kind;
    std::string dest;
    long long   collateral = 0;
};
struct Deal
{
    std::string      action;
    std::string      with;
    Exchange::Bundle bundle;
    int              rev = 0;
};
// Targeting and fire (#619). A lock is a commitment, not a click: it takes a little time, holds
// one of the ship's slots, is shown to the one locked, and is what the guns fire at. Selecting
// (`Command::targetId`) is free and does nothing to anyone.
struct Lock
{
    int id = 0;  // begin locking this ship or structure; the first lock is the active one
};
// The pilot's safety level (#651): 0 green, 1 yellow, 2 red. Account state, so it is a verb.
struct SetSafety
{
    int level = 0;
};
struct Unlock
{
    int id = 0;  // free its slot; 0 -- every lock
};
struct SetActive
{
    int id = 0;  // which held lock the guns address
};
struct Fire
{
    bool on = false;  // the guns, on or off; they fire only at a held active lock
};
// A module of the ship (#619 slice 3, documents/combat_and_flight.md 3.5): switch a slot, or a
// weapon group, or move a slot to another group. Slots are numbered from 1 as the module bar
// shows them, groups from 1 to Ships::MAX_GROUPS. A cycle in progress always completes.
struct Module
{
    int  slot = 0;         // the slot to switch or regroup; 0 -- none
    int  group = 0;        // the group to switch (when `slot` is 0), or the one `slot` moves to
    int  on = -1;          // 1 on, 0 off, -1 toggle; ignored when only regrouping
    bool regroup = false;  // `slot` moves to `group` and nothing is switched
};
}  // namespace Act

using Action =
    std::variant<Act::Dock, Act::Undock, Act::DebugMoney, Act::NameSystem, Act::BuyLicence,
                 Act::SellChart, Act::Refit, Act::SaveDesign, Act::ApplyDesign, Act::RenameDesign,
                 Act::DeleteDesign, Act::SetLivery, Act::Move, Act::Sell, Act::Buy, Act::RentHangar,
                 Act::RequestAssets, Act::Deliver, Act::SwitchShip, Act::BuyShip, Act::InsureShip,
                 Act::PayBounty, Act::AcceptOffer, Act::CompleteMission, Act::GiveOrder,
                 Act::AbortOrder, Act::Jump, Act::Loot, Act::Scan, Act::Deploy, Act::Dismantle,
                 Act::SetDefence, Act::Deal, Act::Board, Act::Lock, Act::SetSafety, Act::Unlock,
                 Act::SetActive, Act::Fire, Act::Module>;

// Entity kind. The wire uses the engine's enum rather than a parallel copy, so there is
// no translation between "what the world says an object is" and "what the snapshot says",
// and no chance of the two drifting apart.
using EntityKind = ::EntityKind;

// --- Snapshot: server -> client ---
struct EntitySnapshot
{
    int         id = 0;
    EntityKind  kind = EntityKind::Unknown;
    Vector2     pos = { 0.0f, 0.0f };
    float       heading = 0.0f;
    float       size = 0.0f;
    FactionId   faction = Factions::Unaffiliated();
    int         role = -1;        // NpcRole as int (-1 — not an NPC)
    float       hullFrac = 1.0f;  // hull fraction 0..1 (for combatants)
    int         ore = -1;         // ResourceType as int for fields (-1 — not a field)
    std::string name;
    // The ship design an NPC or another player flies (#279), by id in data/ships.json; empty
    // for anything else. It is what the client draws, so it is the server's word, not a guess
    // from the role.
    std::string design;
    // What it carries (#343): an NPC hauler's cargo; -1 -- nothing.
    int cargo = -1;  // ResourceType as int
    int cargoAmount = 0;
    // What a wreck or a can holds, per good (#472), filled in from the layout by
    // CompleteFromLayout; empty -- nothing.
    std::vector<int> holds{};
    // A belt's ore (#348): what is left and what it holds full, filled in from the
    // snapshot's `belts` by CompleteFromLayout; -1 -- not a belt, or not told.
    int oreLeft = -1, oreMax = -1;
    int oreCap = -1;  // what it can hold at this moment (#617); equals oreMax for a belt
    // Where a field with a life is in it (#617 slice 3): "arriving" (an omen, nothing to mine
    // yet), "fresh", "mature" or "scattered"; empty for a belt. Read by CompleteFromLayout off
    // the archetype the layout names, so it is not on the wire.
    std::string phase{};
    // What a pilot calls that stretch ("tail streaming"), the phase's word when the archetype
    // has none of its own; filled in the same way (#617 slice 4).
    std::string stage{};
    // Seconds until a field that is still an omen arrives, as of the snapshot; 0 -- not one. From
    // the layout's `completesAt`, the instant it is born (#617 slice 4).
    double arrivesIn = 0.0;
    // Another pilot under the law (#431 slice 10): flagged a criminal -- anyone may shoot them
    // without a crime -- and their security status, -10..+10.
    bool  criminal = false;
    float securityStatus = 0.0f;
    // The livery a player's ship wears (#516); empty for anything else.
    std::string livery{};
    // The armour left, 0..1: the layer over the hull (#464, slice 8); 1 for a ship with none.
    float armourFrac = 1.0f;
    // The shield left, 0..1 (#619): what the target card shows; 1 for a ship with none.
    float shieldFrac = 1.0f;
    // How a ship is moving (#619 slice 2): what the client's angular velocity and hit figure are
    // worked from, and what a hold's follow wants. Ships only; zero for the rest and for one
    // described coarsely, far away.
    Vector2 vel = { 0.0f, 0.0f };
};

// One of the pilot's locks (#619): a target being locked or held, and whether the guns address it.
struct LockView
{
    int   id = 0;
    float progress = 0.0f;  // 0..1; 1 -- held
    bool  held = false;
    bool  active = false;
};
// Somebody locking the pilot, or holding a lock on them (#619). Shown on the instruments, never
// on the object: it names a relation between two ships.
struct LockedByView
{
    int  id = 0;  // the ship locking them: an NPC's or another pilot's
    bool held = false;
};

// One active module as the pilot sees it (#619 slice 3): its slot on the bar is its place in
// the list, from 1. `why` is what keeps a module that is on from running; empty when nothing.
struct ModuleView
{
    std::string id;        // the part, "weapons.laser"; "base.gun"
    int         kind = 0;  // Ships::ModuleKind
    bool        on = false;
    int         group = 1;
    float       cycle = 0.0f;  // seconds a run takes; 0 -- continuous
    float       left = 0.0f;   // seconds left of the run in progress
    std::string why;
    // The capacitor and the hold (#619 slice 4): what a run costs in energy, and the shots left
    // for a gun that fires from the hold -- loaded and in the hold -- or -1 for one that does not.
    float energy = 0.0f;
    int   ammo = -1;
};

// One entry of a player's design library: their name for it, and the design's id.
struct SavedDesign
{
    std::string name;
    std::string design;
};

// The last ship a player lost (#344), as the client's notice and an agent's observe tell
// it. `seq` counts the losses of this session: a new one is one with a higher seq.
struct LossView
{
    int         seq = 0;  // 0 -- none
    std::string hull;     // the hull's name
    std::string system;   // where, by name
    double      value = 0.0;
    double      paid = 0.0;  // what insurance paid
    int         cargo = 0;   // units of cargo lost
    std::string wokeAt;      // "Station, System"; empty -- nowhere took them
};

// One signature in the system, as this pilot's scanner shows it (#346). Until it is resolved
// only its code and how much of it is resolved are known; then what it is, and the object,
// which the pilot's layout now has.
struct SignatureView
{
    std::string code;             // "KQX-417": the same for everyone
    float       progress = 0.0f;  // 0..1; 1 -- resolved
    std::string kind;             // resolved: "wormhole", "hidden base"; empty until then
    int         id = 0;           // resolved: the object's id in the layout
    std::string dest;             // a wormhole: the system it leads to
    // A field's (#617 slice 3): what it is made of, shown once a pass has resolved enough of it
    // (before the rest, as a signature's type is); then how far along it is, and how rich -- a
    // word, never the number.
    std::string matter{};    // "Iron"
    std::string phase{};     // resolved: the stage's word: "fresh", "tail streaming"...
    std::string richness{};  // resolved: "thin", "fair", "rich"...
};
// The ship's scanner (#346): a pass under way until `until` (world time; 0 -- none), and the
// signatures of the system the ship is in, by code.
struct ScanView
{
    double                     until = 0.0;
    double                     seconds = 0.0;  // what a pass takes
    double                     power = 1.0;    // what a pass adds: the rule times the probes
    std::vector<SignatureView> sigs;
};

// A licence to build (#431 slice 6), as one pilot sees it. In the snapshot: what the holder of
// the system the pilot is in asks of whoever builds there, and where the pilot's party -- their
// corporation, or themselves in none -- stands with it; `holder` empty where none is needed.
// In a CorpView: one of the corporation's licences, by `system`. Its own type rather than
// fields of the player's view because the corporation's view lists the same thing per system.
struct LicenceView
{
    std::string system;            // the system's id (a CorpView's; the snapshot's is its own)
    std::string holder;            // who grants it, as a player reads it; empty: none needed here
    std::string party;             // whose it would be: "you", or the corporation's name and ticker
    bool        admitted = false;  // the holder would grant it: the standing, or the policy
    std::string why;               // ...and why it would not
    double      rent = 0.0;        // a period's rent
    double      periodDays = 7.0;
    // Where the holder sells it (#509): the name of its station, or of a structure of its, in
    // the system -- and whether the pilot is docked at one now, where it is bought.
    std::string where;
    bool        atHolder = false;
    std::string state = "none";  // "none", "licensed", "unpaid" or "trespass"
    double      until = 0.0;     // licensed: paid to; unpaid: lapses at (world time)
    bool canPay = false;  // this pilot may buy it: one in no corporation, or its CEO or a director
};

// The pilot's hangar at the station docked at (#472), when it keeps hangars: how much it holds
// and how much more may be rented, the rent, and what is in it. `capacity` 0: none here.
struct HangarView
{
    int              capacity = 0;  // free + rented, at most `most`
    int              free = 0;      // units free at every station
    int              rented = 0;    // units rented on top
    int              most = 0;      // the most one pilot may have here: the archetype's storage
    double           rentPerUnit = 0.0;  // a unit's rent for a period
    double           periodDays = 0.0;
    double           paidUntil = 0.0;  // world time; 0: no rent running
    double           owed = 0.0;       // unpaid rent: the hangar is closed until it is paid
    std::vector<int> goods;            // per good, AllResourceTypes order
};

// One division of the storage docked at that the pilot's role may see (#472 slice 5): what it
// holds per good, how much more it takes (the structure's room is shared by every division and
// hangar in it) and whether the role may put into it and take from it.
struct DivisionView
{
    std::string      id;    // "shared", "stock", "command"
    std::string      name;  // what the corporation calls it
    std::vector<int> goods;
    int              capacity = 0;
    bool             canPut = true;
    bool             canTake = true;
};

// A hangar the pilot keeps at another station (#472), with what it would cost to have it
// brought to where they are docked by the NPC delivery service: the route's quote, times the
// hostility surcharge when its faction refuses the pilot. `why` non-empty: it cannot be quoted.
struct LockedHangarView
{
    std::string      key;     // what a delivery request names it by
    std::string      name;    // the station
    std::string      system;  // and where
    std::vector<int> goods;
    double           fee = 0.0;
    double           hours = 0.0;
    std::string      why;
    bool             hostile = false;  // its faction refuses the pilot: the fee carries a surcharge
};
// Goods on their way to one of the pilot's hangars.
struct ShipmentView
{
    std::string      from;
    std::string      to;
    double           hours = 0.0;  // left to go
    std::vector<int> goods;
};

// One place the pilot keeps something (#472 slice 9): a hangar, a structure's storage, a parked
// ship's hold, or goods in transit. `kind` is "hangar", "storage", "ship" or "transit";
// `system` is where it is by id (empty for goods in transit), for the route planner.
struct AssetView
{
    std::string      kind;
    std::string      name;
    std::string      system;
    std::string      systemName;
    std::vector<int> goods;
    std::string      note;  // "closed: rent owed", "out of reach: hated by ...", a hull's name
    bool             locked = false;
};

// A ship or a structure in a bundle, as the server describes it to the one reading (#473 slice
// 5). Nothing here is typed by a player: `title` says what it is, each of `lines` one fact a
// buyer needs (a ship's hull, fit, hold and that its insurance lapses; a structure's system,
// tier, damage, licence, debts and what the sale does to who holds the system), and `problem`
// is what would stop the deal as it stands -- told before anyone accepts.
struct OfferView
{
    std::string              kind;  // "ship" or "structure"
    std::string              ref;   // a ship's id (#356), or a structure's id in this system
    std::string              title;
    std::vector<std::string> lines;
    std::string              problem;  // empty: nothing in the way
};

// One side of a direct trade, as the server describes it (#473). On the receiving side a chart
// carries what is new to the reader instead of a system.
struct TradeSideView
{
    std::string                      name;
    std::vector<Exchange::GoodLine>  goods;
    long long                        credits = 0;
    std::vector<Exchange::ChartLine> charts;
    std::vector<OfferView>           assets;  // ships and structures (slice 5)
    bool                             confirmed = false;
};
// The direct trade the pilot is in, or the pilots asking to start one (#473). `rev` is what a
// confirm must carry back; `fee` is what each side pays the station's holder.
struct TradeView
{
    std::string              with;    // empty: no trade yet
    std::string              asking;  // a pilot this one has asked to trade, who has not answered
    int                      rev = 0;
    TradeSideView            mine, theirs;
    double                   fee = 0.0;
    std::string              problem;  // why it cannot be confirmed as it stands, if so
    std::vector<std::string> invites;  // docked here, asking to trade with this pilot

    bool Empty() const { return with.empty() && asking.empty() && invites.empty(); }
};

// One exchange contract as the server describes it to the pilot reading it (#473): who gives
// what for what, where, until when, and whether this pilot may take it. A chart in the giving
// bundle is told as what is new to this pilot, never by name.
struct DealView
{
    int                             id = 0;
    std::string                     issuer;  // a pilot's name, or a corporation's name and ticker
    std::string                     to;      // empty: open; else who may take it
    std::string                     place;   // the station and its system
    std::string                     system;
    bool                            here = false;  // at the station this pilot is docked at
    bool                            mine = false;  // posted by this pilot, or their corporation
    double                          deadline = 0.0;
    std::vector<Exchange::GoodLine> give, ask;
    long long                       giveCredits = 0, askCredits = 0;
    std::vector<std::string>        giveCharts;
    std::vector<OfferView>          giveAssets;  // ships and structures it gives (slice 5)
    double fee = 0.0;  // what taking it costs the taker in the market's fee
    // Courier (#473 slice 4). `giveCredits` is the reward, `give` the goods carried.
    std::string kind;  // "exchange" or "courier"
    std::string dest;  // where it is carried: "Station, System"
    long long   collateral = 0;
    double      cover = 0.0;         // the share of the goods' value, there, the collateral covers
    double      value = 0.0;         // that value
    std::string carrier;             // the courier, once taken
    bool        carried = false;     // this pilot is carrying it
    bool        canDeliver = false;  // docked at its destination with the goods in the hold
    double      quoteFee = 0.0;      // the NPC service's price for the same route; 0: none
    double      quoteHours = 0.0;
    std::string quoteWhy;            // why the service will not carry it
    bool        canService = false;  // the issuer may send it by the service instead
    bool        canAccept = false;
    std::string why;   // when it cannot be taken now
    std::string note;  // a price far from the market's, said
};

// Player ship state in the snapshot.
struct PlayerView
{
    // The hangar, as the server sees it (#5). The client used to keep this itself, which
    // meant it survived nothing and could be disagreed with.
    std::vector<int> ownedShips;
    // Where each of those hulls is (#472 slice 8): "Station, System" for one parked, empty
    // for the one flown or one wherever the pilot docks; and whether it is where the pilot is
    // docked now, so it can be switched to.
    std::vector<std::string> shipPlaces;
    std::vector<int>         shipHere;
    int                      shipIndex = 0;
    // The design each of those hulls flies, in the same order (#279 fitting): the hull's
    // stock design until it is refitted, then one the server filed. Every id here that is
    // not a stock one has had its DesignDef sent first.
    std::vector<std::string> shipDesigns;
    // The account's saved designs, by name (#279 fitting, step 3); each id that is not a
    // stock one has had its DesignDef sent first, so the client can price and derive it.
    std::vector<SavedDesign> library;
    // The livery the pilot paints their ships in (#516); empty -- the default plating.
    std::string livery;
    // What each of those hulls is insured for, in the same order; 0 -- not insured (#344).
    std::vector<double> insured;
    LossView            loss;
    ScanView            scan;     // (#346)
    LicenceView         licence;  // building in the system the pilot is in (#431 slice 6)
    HangarView          hangar;   // the pilot's hangar where docked (#472)

    Vector2 pos = { 0.0f, 0.0f };
    Vector2 vel = { 0.0f, 0.0f };
    float   heading = 0.0f;
    float   hull = 0.0f, maxHull = 0.0f, shields = 0.0f, maxShields = 0.0f;
    float   armour = 0.0f, maxArmour = 0.0f;  // the layer between them (#464, slice 8)
    // The shield waits `shieldWait` seconds after a hit before it refills (#619 slice 4); the
    // capacitor every active module draws on, what is in it, what it holds and what it refills.
    float shieldWait = 0.0f;
    float energy = 0.0f, maxEnergy = 0.0f, recharge = 0.0f;
    int   cargoUsed = 0, cargoCap = 0;
    int   oreCap = 0;           // of cargoCap, the room only mined goods may fill (#572)
    int   dockedStationId = 0;  // docked station id (0 — in flight); server-authoritative
    int   warpPhase = 0;        // 0 none, 1 aligning, 2 warp
    // Server-authoritative navigation (warp/autopilot): the client mirrors it and keeps
    // no warp-timer scale of its own (otherwise "bar ready" and flight start diverge).
    float   warpAlign = 0.0f;  // remaining warp spin-up timer
    Vector2 warpTarget = { 0.0f, 0.0f };
    float   warpDrop = 0.0f;     // warp exit distance
    bool    warpViaSet = false;  // still on the first leg of a bent warp (#160)
    Vector2 warpVia = { 0.0f, 0.0f };
    bool    autopilot = false;
    Vector2 apTarget = { 0.0f, 0.0f };
    float   apStop = 0.0f;  // autopilot stop distance
    // The standing hold, if any (#157). Mirrored like the warp and the autopilot: the
    // client has to have it in order to replay unacknowledged inputs on top of a snapshot,
    // and it is what the HUD reports the ship is doing.
    int                     holdMode = 0;  // 0 none, 1 orbit, 2 keep at range, 3 follow (#298)
    int                     holdTargetId = 0;
    float                   holdRange = 0.0f;
    bool                    stabilizer = true;
    bool                    mining = false;
    bool                    weaponOn = false;  // any weapon module on
    std::vector<ModuleView> modules;           // the module bar (#619 slice 3)
    // Targeting (#619): the locks held or forming (the active one flagged), how many the ship
    // may hold and from how far, and who is locking it.
    std::vector<LockView>     locks;
    int                       lockMax = 0;
    float                     lockRange = 0.0f;
    std::vector<LockedByView> lockedBy;
    bool                      docked = false;
    int                       nearbyStationId = 0;
    int                       lastInput = 0;  // last input number the server processed (ack, M4e)
    // The running standing order, so a client can see what it asked for is under way.
    // The journal (#29) reports outcomes; this reports what is in progress.
    int              orderKind = 0;    // Orders::Kind as int
    int              orderStatus = 0;  // Orders::Status as int
    int              orderId = 0;
    std::string      orderDetail;  // why it finished or failed
    std::vector<int> cargoByType;  // remaining cargo per resource (AllResourceTypes order)
    // The storage of the structure the ship is docked at (#438), when it is the pilot's side's:
    // its capacity (0 -- none here, or not theirs) and what it holds per good, in the same order.
    int                           storageCap = 0;
    int                           storageUsed = 0;  // the volume kept in all of it (#555)
    std::vector<int>              storedByType;
    std::vector<DivisionView>     divisions;  // the divisions this pilot may see (#472 slice 5)
    std::vector<LockedHangarView> locked;     // hangars out of reach, with the price to fetch them
    std::vector<ShipmentView>     shipments;  // goods on their way (#472 slice 6)
    TradeView                     trade;      // a direct trade, or the invitations to one (#473)
    std::vector<DealView>         board;      // exchange contracts here and the pilot's own (#473)
    // Everything the pilot owns, by place, in the one snapshot that follows a request for it
    // (#472 slice 9): `hasAssets` says this is that one.
    bool                   hasAssets = false;
    std::vector<AssetView> assets;
    // The ships and structures this pilot may put in a trade or a contract here (#473 slice 5),
    // each described; sent once, with the next snapshot, after a deal action "list".
    bool                   hasOffers = false;
    std::vector<OfferView> offers;
    // ...and with them what a courier contract may be sent to ("Station, System", the stations
    // this pilot knows that keep hangars) and what posting any contract costs (#648).
    std::vector<std::string> destinations;
    double                   postingFee = 0.0;
    // Player account (server-authoritative, M4f): the client shows it as a mirror.
    // reputation/bounty — per faction (index = FactionId in this process's registry; on the
    // wire, keyed by faction id), skillXp — Piloting/Mining/Trading.
    double              money = 0.0;
    std::vector<float>  reputation;  // one per faction
    std::vector<double> bounty;      // one per faction
    std::vector<float>  skillXp;     // 3 skills (Piloting/Mining/Trading)
    // Under the law (#431 slice 10): the pilot's security status, -10..+10, and the seconds
    // left on their criminal flag (0 -- not flagged).
    float  securityStatus = 0.0f;
    double criminalLeft = 0.0;
    // The pilot's safety level (#651): 0 green (a criminal act is refused), 1 yellow (asked
    // about once), 2 red (allowed).
    int safety = 0;
};

// Trade acknowledgment (server -> client): what a sale or a purchase came to, for the client
// to say. The account itself is the server's, mirrored in the snapshot.
struct TradeAck
{
    int    type = 0;       // ResourceType as int
    int    sold = 0;       // actually sold
    double gross = 0.0;    // gross revenue at the server price
    double revenue = 0.0;  // net revenue the server credited to the account (for display)
    int    bought = 0;     // actually bought (#343)
    double cost = 0.0;     // what the purchase took from the account, the fee included
    double fee = 0.0;      // the fee in either (#348)
};

// Mission view in the snapshot (server-authoritative, M4f-2). Render-independent copy
// of Mission: stations addressed by stable id, completable computed by the server.
struct MissionView
{
    int         type = 0;  // MissionType as int
    FactionId   faction;   // the issuer
    std::string title;
    std::string description;
    int         giverStationId = 0;
    int         destStationId = 0;
    int         offerId = 0;   // an offer's number, which accepting it names (#425)
    int         resource = 0;  // ResourceType as int
    int         targetCount = 0;
    int         progress = 0;
    double      rewardMoney = 0.0;
    float       rewardRep = 0.0f;
    double      marketValue = 0.0;  // what the goods would sell for where it is handed in
    bool        completable = false;
    // A plan's job (#345): the plan, the system it is about -- by id and by name, since the
    // client sees only its own -- by when it must be done (world time; 0 for no time), and a
    // supply job's site when it is in the recipient's system (0 otherwise).
    int         planId = 0;
    std::string systemId;
    std::string systemName;
    double      deadline = 0.0;
    int         siteId = 0;
    std::string siteName;  // ...and a supply job's site by name, wherever it is (#429)
    // A siege's job, either side's (#407): the faction it is against. The issuer is the side
    // it is for.
    FactionId against = Factions::Unaffiliated();
    // An escort job's convoy (#430), as it is now rather than as the description had it when
    // the job was posted: the system it is in -- crossing it, or waiting there to set out --
    // by id and by name; the next system on its way (empty in the last one, where its site
    // is); its hauler and the warships with it, by entity id, only while they are in the
    // recipient's system (0 and none otherwise); and whether the pilot has been with it.
    std::string      convoySystemId;
    std::string      convoySystemName;
    std::string      convoyNextName;
    bool             convoyMoving = false;  // on its way; false -- waiting to set out
    int              haulerId = 0;
    std::vector<int> convoyEscortIds;
    bool             rode = false;
};

// Snapshot of the player's system — what the client draws.
struct Snapshot
{
    std::string systemId;
    // The world's clock, in seconds (#192). Everything that moves is a function of time
    // (#136), and with each client's own clock two players saw one station turned two
    // ways; with this they share the phase as well as the rate.
    double                      time = 0.0;
    PlayerView                  player;
    std::vector<EntitySnapshot> entities;
    std::vector<FireEvent>      fires;
    std::vector<Ev::Event>      events;  // journal entries the client has not seen (#29)
    // The system's market, per good in AllResourceTypes order (#343): what it pays for a unit
    // now, what it asks for one, and how many it holds.
    std::vector<float> marketPrices;
    std::vector<float> marketAsk;
    std::vector<int>   marketStock;
    std::vector<int>   marketMakes;  // 1 where the market makes or uses the good (#572), else 0
    std::vector<int>
        marketTarget;  // each good's target here, whole units: its price curve's centre (#572)
    // What is left of each belt in the system (#348), by entity id: the ore now and full. It
    // changes as the belts are mined and grow back, which the layout does not follow.
    struct BeltOre
    {
        int id = 0, ore = 0, max = 0;
        int cap = 0;  // what it can hold now: a field with a life thins (#617); a belt, `max`
    };
    std::vector<BeltOre>     belts;
    std::vector<TradeAck>    tradeAcks;      // one-shot trade acknowledgments (M4e-3b)
    std::vector<MissionView> missionOffers;  // docked station board (empty outside dock)
    std::vector<MissionView> missionActive;  // player's active missions (M4f-2)
};

// Static description of a system entity, for building the client proxy WITHOUT
// access to the live server world (layout, M4d-3c). Sent once on entering a system;
// dynamics (position/heading/hull) arrive in Snapshot by id. Carries what the engine
// entity's constructor/Draw needs. NPCs are NOT included here (they are snapshot dynamics).
struct EntityLayout
{
    int         id = 0;
    EntityKind  kind = EntityKind::Unknown;
    Vector2     pos = { 0.0f, 0.0f };
    float       size = 0.0f;
    Color       color = { 255, 255, 255, 255 };
    std::string name;
    FactionId   faction = Factions::Unaffiliated();
    int         subType = 0;         // StarType/PlanetType/StationRole as int
    float       orbitRadius = 0.0f;  // planet: orbit radius (for the ring)
    int         resource = -1;       // ResourceType: planet deposit / field ore (-1 none)
    double      reward = 0.0;        // derelict: loot reward
    std::string dest;                // gate: destination system id
    // The archetype id (#195). What an object can do is its components (#34), and a client
    // or an agent that knows the archetype can ask the registry instead of guessing from
    // the kind -- which a dock a player builds (#44) would not match.
    std::string archetype;
    // Who put it there (#38): an account name, or empty for the world itself -- everything
    // the region and the data files make. Carried so a client can tell a player's structure
    // from the world's without asking; what an owner may do with it is the server's call.
    // A structure may be a corporation's, "corp:<id>" (#468), or a faction's, "faction:<id>".
    std::string owner;
    // ...as a player reads it (#468): the pilot, "Name [TICK]", a faction's name, or
    // "abandoned" for a disbanded corporation's. Empty for the world's.
    std::string ownerName;
    bool        looted = false;  // derelict: already searched -- a wreck changes once (#38)
    // derelict: what a wreck or a can holds (#343, #472), how many of each good in
    // AllResourceTypes order; empty -- nothing. A search or a move that takes part of it is a
    // change, and comes as a delta.
    std::vector<int> holds{};
    // A structure's time line, in world seconds (#39). While `completesAt` is ahead of the
    // clock it is a site and `archetype` is what it will become; 0 -- built. `expiresAt` 0 --
    // it stays. Instants rather than a progress figure, so the site advances on every client
    // without another word from the server. For a gate, `expiresAt` is when an unstable
    // wormhole mouth collapses unless it is anchored (#342 S4); 0 -- it stays.
    double startedAt = 0.0;
    double completesAt = 0.0;
    double expiresAt = 0.0;
    // A structure's blueprint and the damage it has taken (#39). Its hull at any instant is
    // Structure::MaxHull of the time line, so a site's grows on every client with no word
    // from the server; a hit is a change and comes as a delta.
    // The damage is as of `damagedAt`, and it mends from then at the blueprint tier's rate
    // (#431 D1) unless `mends` is false -- a faction's outpost nobody supplies -- so a client
    // shows it mending with no word from the server, as it shows a site going up.
    std::string blueprint;
    // The blueprints it grew through before this one, the first first (#438): what taking it
    // apart returns is every tier's share, and a client shows it before asking.
    std::vector<std::string> grewFrom;
    float                    damage = 0.0f;
    double                   damagedAt = 0.0;
    bool                     mends = true;
    // A player's armed structure's rules of engagement (#340): what it fires at, and so what
    // it costs its owner. Default -- return fire.
    Defence defence;
    // Whether it stands by the holder's leave (#431 slice 6): LicenceState as int, and the
    // instant that goes with it -- paid to while licensed, lapsing at while unpaid.
    int    licence = 0;
    double licenceUntil = 0.0;
};

// Full static "layout" of a system — what the client builds the world proxy from.
struct SystemLayout
{
    std::string systemId;
    // How many times this system's static layer has changed since the server started
    // (#38). A delta carries the revision it brings the system to, so a client that was
    // sent a layout already containing a change can tell the delta about it is old news.
    int                       rev = 0;
    std::vector<EntityLayout> entities;
};

// What changed in a system's static layer since the last delta (#38): sent to everyone
// standing in that system, in between the snapshots, instead of the whole layout again.
//
// `added` and `changed` are both the object's whole current description, so applying one
// is a replace rather than a patch, and applying it twice is the same as once. They are
// kept apart because they mean different things to a player -- a structure appearing is
// news, a wreck being searched is not.
//
// The ordering guarantee lives on the server: a delta is sent before any snapshot built
// after the change, on the same ordered connection, so a client never sees a snapshot
// that refers to an object its layout does not have -- or misses that one is gone.
struct LayoutDelta
{
    std::string               systemId;
    int                       rev = 0;  // the revision this delta brings the system to
    std::vector<EntityLayout> added;
    std::vector<EntityLayout> changed;
    std::vector<int>          removed;
};

// What of the static layer only its owner may read (#340): an armed structure's allow-list,
// which says whom its owner trusts. Everyone in a system is sent the same layout and the
// same deltas, so the server cuts them for each viewer before they go: an entity `viewer`
// does not own keeps its mode and threshold, and its lists are emptied. An empty `viewer`
// owns nothing. True when anything was cut.
bool ForViewer(std::vector<EntityLayout>& v, const std::string& viewer);
bool ForViewer(SystemLayout& lay, const std::string& viewer);
bool ForViewer(LayoutDelta& d, const std::string& viewer);
// ...and the same for a viewer who may read more than their own (#347): `reads(owner)` says
// whether they may read what `owner` keeps private -- their own, and as the CEO or a director
// of a corporation, its members'.
using ReadsOwner = std::function<bool(const std::string& owner)>;
bool ForViewer(std::vector<EntityLayout>& v, const ReadsOwner& reads);
bool ForViewer(SystemLayout& lay, const ReadsOwner& reads);
bool ForViewer(LayoutDelta& d, const ReadsOwner& reads);
// Whether the delta carries anything only `account` may read, so theirs is not everyone's.
bool OwnsPrivate(const LayoutDelta& d, const std::string& account);
bool OwnsPrivate(const LayoutDelta& d, const ReadsOwner& reads);

// A client's copy of the static layer of the system it is in, kept current by layouts and
// deltas. Both clients -- the game and econagent -- keep one, so the rule for applying a
// delta lives here once rather than twice.
struct LayoutMirror
{
    std::string                 systemId;
    int                         rev = 0;
    std::map<int, EntityLayout> byId;

    // A whole layout replaces everything: it is sent on entering a system.
    void Reset(const SystemLayout& lay);
    // Applies a delta for this system that is newer than what is held. False -- and
    // nothing touched -- for a delta about another system (one sent just before a jump)
    // or one the layout already included (a layout built after the change, sent before
    // the delta about it).
    bool Apply(const LayoutDelta& d);
};

// Per-system statistics for the galaxy map (M4e-3c): dynamics the server computes
// (macro) — the client does not simulate them itself, so it receives them by snapshot.
struct GalaxySystemStat
{
    std::string id;
    float       security = 0.5f;
    int         pirates = 0;
    float       prosperity = 0.5f;
    FactionId   controller = Factions::Unaffiliated();
    // Whether the controller holds it, so its law applies (#340): what a structure firing
    // first there costs its owner is read from this and the controller.
    bool claimed = false;
    // The player corporation that holds it (#431 slice 5): its id, ticker and name, empty for
    // none -- a client knows only its own corporation, so the rest travels with the id.
    // (Braced: an aggregate initialised without them is not a missing initializer.)
    std::string holder{};
    std::string holderTicker{};
    std::string holderName{};
    // The share of a trade its markets take (T3): the holder's tax. Below zero: the standard
    // fee (Goods::Rules().fee) -- which is what it is wherever no corporation holds.
    float fee = -1.0f;
    float FeeOr(float standard) const { return fee < 0.0f ? standard : fee; }
    // The front line (#431 D3): another side holds it, and the recipient's corporation may
    // besiege or lay a claim there -- it holds a system next door, or one next door is nobody's.
    // False for a pilot in no corporation, and wherever nobody else holds.
    bool front = false;
    // Charts (#346, #431 slice 16): docked at a faction's station, what it would pay the
    // recipient for what they have of this system, in whole credits -- 0 when it would pay
    // nothing -- and what that is, in a few words ("new system, 2 changes, 1 hidden find").
    int         chartPrice = 0;
    std::string chartWhat{};
    // What the region's NPCs fly (#464, slice 7), as the pilot's charts know it: "lasers 68%,
    // railguns 32%; heavy hulls 49%, ..." (Ships::StyleWords). Sent only for a system the
    // recipient knows, so a region's fit is part of what a chart is worth; empty for none.
    std::string fits{};
    // What building here takes (#509): the holder whose licence it needs, as a player reads
    // it, and its rent a week -- empty for a system anyone builds in (and for one the
    // recipient's own corporation holds, which the client sees from `holder`).
    std::string licenceBy{};
    double      licenceRent = 0.0;
};

// Galaxy snapshot: statistics for the systems on the recipient's charts + a news feed (#431:
// each pilot's own). Sent by the server periodically (about once a second) — the networked
// galaxy map comes alive.
struct GalaxyState
{
    std::vector<GalaxySystemStat> systems;
    std::vector<std::string>      events;
    // The faction whose station the recipient is docked at, which buys charts (#431 slice 16),
    // and what its treasury holds to pay with; `chartBuyer` false: not docked at one.
    bool      chartBuyer = false;
    FactionId chartFaction = Factions::Unaffiliated();
    double    chartTreasury = 0.0;
};

// What a design a player made is (#279 fitting), sent once per connection the first time a
// client meets its id, and before any snapshot that names it -- the rule LayoutDelta keeps
// (#38). A stock design is never sent: both sides read it from ships.json. The id is a hash
// of the design (Ships::ContentId), and a decoder checks it, so a definition can never
// rename another one.
struct DesignDef
{
    Ships::Design design;  // design.id is the id
};

// The server's faction registry (#355, #342 S5): every faction it has, and every pair whose
// stance is not neutral. Sent at login before the index, and again whenever the registry
// grows -- a region opening with natives of its own -- so a client and an agent know a
// faction the server made by its name rather than reading it as unaffiliated. A client adds
// what it lacks to its own registry (Factions::Add) and takes the server's stances.
struct FactionRelation
{
    std::string a, b;  // faction ids
    Stance      stance = Stance::Neutral;
};
struct FactionList
{
    std::vector<FactionDef>      factions;  // id, name, colour, lawful, kind; no temperament
    std::vector<FactionRelation> relations;
};
// This process's registry as the message.
FactionList RegistryMessage();
// ...and a message into this process's registry: the factions it lacks added, every stance
// the message names set.
void ApplyFactions(const FactionList& list);

// --- Chat (#347) ---------------------------------------------------------------------------
// Pilots talk: to the system they are in, to one pilot by name, and the server's operator to
// everyone. Talking is not a tick of anything, so it is not a Command -- one would carry the
// text sixty times a second, or spend a tick budget a sentence has no business spending.

// What a pilot says (client -> server). `to` empty: the local channel, everyone in the
// system; otherwise the pilot it is for, by account name. The server cleans the text up
// (Chat::Sanitize) and decides who hears it.
struct ChatSay
{
    std::string to;
    std::string text;
    // "corp": to every online member of the sender's corporation (#347), `to` ignored;
    // empty: as `to` says.
    std::string channel;
};

// One line as a client shows it (server -> client).
struct ChatLine
{
    // "local" -- said in a system to everyone there; "private" -- from one pilot to another,
    // sent to both; "server" -- the operator, to everyone; "notice" -- the server, to this
    // pilot alone: why a line was not sent.
    std::string channel;
    std::string from;    // who said it; empty for the server
    std::string to;      // a private line's recipient
    std::string system;  // where a local line was said
    std::string corp;    // a corp line's corporation, by ticker (#347)
    std::string text;
    long long   at = 0;  // when, in Unix seconds
    // Said before this pilot arrived: the short history a system gives whoever comes in.
    bool history = false;
};
struct ChatLines
{
    std::vector<ChatLine> lines;
};

// Who is in the local channel (server -> client): sent on entering a system and whenever
// someone comes or goes. Account names, sorted.
struct ChatMembers
{
    std::string              system;
    std::vector<std::string> pilots;
    // Each pilot's corporation ticker, in the same order; empty for one in none (#347).
    std::vector<std::string> corps;
};

// --- Corporations (#347) -------------------------------------------------------------------
// A corporation is its own registry on the server (Corps::Registry), not a faction: it is
// named by a string id, and by its ticker where a player reads it.

// A verb (client -> server): "create" (name, ticker), "invite" (pilot), "join" and "decline"
// (ticker), "leave", "kick" (pilot), "role" (pilot, role: "ceo", "director", "member"); a
// holder's policies (#431 slice 5): "tax" (value: a percentage, or "standard") and "docking"
// (value: "own", "allies", "all"); and "police" (system, value: credits an hour, or "none"),
// what it pays for police in a system it holds (#431 slice 11); "transfer" (value: a
// structure's id; system: where it is, or empty for where the pilot is; pilot or ticker: to
// whom), a structure handed over, and "take" (value, system), an abandoned one taken (#468). Not a
// tick of anything, like a chat line. The answer is a chat notice to the sender, and a CorpView to
// everyone whose picture of it changed.
struct CorpAct
{
    std::string verb;
    std::string name;
    std::string ticker;
    std::string pilot;
    std::string role;
    std::string value{};      // braced: the verbs without one leave it out
    std::string system{};     // "police", "patrol": the system, by id or by name
    std::string design{};     // "patrol": a name in the sender's design library, or a stock id
    std::string engage{};     // "patrol": "hold", "return", "enemies", "strangers"; empty: as was
    std::string threshold{};  // "patrol": the rules' standing threshold; empty: as was
    std::string allow{};      // "patrol": the allow-list, comma separated, "none"; empty: as was
    std::string right{};      // "division": "view", "put" or "take"; empty: only the label
};

// One line of a corporation's treasury ledger (#509), newest first in a CorpView: `kind` is
// deposit, withdraw, fees, rent_paid, rent_received, police, patrol or ships; `amount` is
// signed credits; `count` how many flows a line sums.
struct LedgerLine
{
    long long   at = 0;  // Unix seconds
    std::string kind;
    std::string who;
    std::string note;
    double      amount = 0.0;
    int         count = 1;
};

// A patrol a corporation keeps (#431 slice 12): where, how many it keeps and how many stand
// there now, the design they fly and whom they engage, and what it costs an hour.
struct PatrolView
{
    std::string system;
    std::string systemName;
    int         ships = 0;
    float       present = 0.0f;
    std::string design;
    std::string engage;            // EngageName
    float       threshold = 0.0f;  // ...below which a faction is an enemy
    std::string allow;             // AllowListText: whom it lets be on strangers
    double      upkeep = 0.0;
};

// One whom a corporation declared hostile (#466): a faction or another corporation.
struct EnemyView
{
    std::string kind;  // "faction" or "corp"
    std::string id;    // the faction's registry id, or the corporation's ticker
    std::string name;
};

struct CorpMember
{
    std::string pilot;
    std::string role;  // "ceo", "director", "member"
    bool        online = false;
};
struct CorpInvite
{
    std::string name;
    std::string ticker;
    std::string by;
    long long   at = 0;  // Unix seconds
};
// One pilot's corporation as they see it (server -> client): sent at login and whenever it
// changes -- someone joins, leaves, comes online, is given a role -- and the invites waiting
// for them. `id` empty: in none.
// A corporation's office at an NPC station (#572, slice 12), as its members read it.
struct OfficeView
{
    std::string system;   // the system's id
    std::string station;  // the station's name
    double      rent = 0.0;
    double      periodDays = 7.0;
    double      until = 0.0;     // paid to, world time
    std::string state = "paid";  // paid, unpaid (grace), locked, or moving (station destroyed)
    int         held = 0;        // volume in its divisions...
    int         units = 0;       // ...of the room it has
};

struct CorpView
{
    std::string             id;
    std::string             name;
    std::string             ticker;
    long long               founded = 0;
    std::vector<CorpMember> members;
    std::vector<CorpInvite> invites;  // waiting for this pilot's answer
    // Its money and what it holds (#431 slice 5): the treasury, the tax at its markets as a
    // share (the standard one when it set none), its docking policy ("own", "allies", "all"),
    // and the systems it holds, by id.
    double                   treasury = 0.0;
    std::vector<LedgerLine>  ledger;  // the treasury's last lines, newest first (#509)
    float                    tax = 0.0f;
    std::string              docking = "all";
    std::vector<std::string> holds;
    // Its licences to build in other holders' systems (#431 slice 6).
    std::vector<LicenceView> licences;
    // Its offices at NPC stations (#572).
    std::vector<OfficeView> offices;
    // What it pays for police in each system it holds (#431 slice 11), in credits an hour,
    // by system id; a system it pays nothing in is not listed.
    std::map<std::string, double> police;
    // Its patrols (#431 slice 12), by system id.
    std::vector<PatrolView> patrols;
    // Whom it declared hostile (#466): what its patrols and armed structures on "enemies" fire
    // on first, beside the summed standing.
    std::vector<EnemyView> enemies;

    // This pilot's role in it; empty when in none.
    std::string RoleOf(const std::string& pilot) const;
    bool        Has(const std::string& pilot) const { return !RoleOf(pilot).empty(); }
};

// JSON serialization. Decode* return false on a broken/unsuitable message.
// Fills in what the per-tick snapshot deliberately leaves out (#16, #97). A star does not
// move, change name or change owner, so a snapshot carries neither those fields nor, for
// anything that does not move at all, the entity itself -- all of it is in the
// SystemLayout the client was given on entry.
//
// Both clients call this on every snapshot they accept, and afterwards the entity list is
// the whole system again. That is the point: the arrangement lives here, and nothing
// downstream -- proxies, the overview, the target panel, an agent's observation -- has to
// know that half its world arrived an hour ago.
void CompleteFromLayout(Snapshot& s, const std::map<int, EntityLayout>& layout);

std::string EncodeHello(const Hello& h);
bool        DecodeHello(const std::string& s, Hello& out);
std::string EncodeBye(const Bye& b);
bool        DecodeBye(const std::string& s, Bye& out);
std::string EncodeStarts(const Starts& s);
bool        DecodeStarts(const std::string& s, Starts& out);
std::string EncodeChooseStart(const ChooseStart& c);
bool        DecodeChooseStart(const std::string& s, ChooseStart& out);
std::string EncodeChallenge(const Challenge& c);
bool        DecodeChallenge(const std::string& s, Challenge& out);
std::string EncodeAuth(const Auth& a);
bool        DecodeAuth(const std::string& s, Auth& out);
std::string EncodeCommand(const Command& c);
bool        DecodeCommand(const std::string& s, Command& out);
// An Action is one message of type "act", the verb tagged in `verb` (#354).
std::string EncodeAction(const Action& a);
bool        DecodeAction(const std::string& s, Action& out);
// A whole snapshot, every entity in full: what a SnapshotSender sends when it has no state
// the client acknowledged, and what a test or a selftest sends when it wants no state at all.
// DecodeSnapshot reads only a whole one; a delta needs the SnapshotReceiver that holds its
// base, and is refused here rather than read as a world with most of it missing.
std::string EncodeSnapshot(const Snapshot& s);
bool        DecodeSnapshot(const std::string& s, Snapshot& out);
std::string EncodeLayout(const SystemLayout& s);
bool        DecodeLayout(const std::string& s, SystemLayout& out);
std::string EncodeLayoutDelta(const LayoutDelta& d);
bool        DecodeLayoutDelta(const std::string& s, LayoutDelta& out);
std::string EncodeDesignDef(const DesignDef& d);
bool        DecodeDesignDef(const std::string& s, DesignDef& out);
std::string EncodeGalaxy(const GalaxyState& s);
bool        DecodeGalaxy(const std::string& s, GalaxyState& out);
std::string EncodeFactions(const FactionList& f);
bool        DecodeFactions(const std::string& s, FactionList& out);
std::string EncodeChatSay(const ChatSay& c);
bool        DecodeChatSay(const std::string& s, ChatSay& out);
std::string EncodeChatLines(const ChatLines& c);
bool        DecodeChatLines(const std::string& s, ChatLines& out);
std::string EncodeChatMembers(const ChatMembers& m);
bool        DecodeChatMembers(const std::string& s, ChatMembers& out);
std::string EncodeCorpAct(const CorpAct& a);
bool        DecodeCorpAct(const std::string& s, CorpAct& out);
std::string EncodeCorpView(const CorpView& v);
bool        DecodeCorpView(const std::string& s, CorpView& out);

// The galaxy index (#206): which systems exist, their names, map positions, security and
// owners, the links between them and where a new player starts. The server sends it at
// login, before the first layout, and again whenever the index changes -- a generated
// region (#140) exists only on the server, so a client reading its own data folder would
// never see it. `SystemInfo::file` is the server's business and is not sent; a decoded
// index has it empty.
std::string EncodeUniverse(const WorldLoader::Universe& u);
bool        DecodeUniverse(const std::string& s, WorldLoader::Universe& out);

// --- Snapshot deltas and the area of interest (#349) ---
//
// A snapshot was the whole of what a player could see, twenty times a second, whether or not
// any of it had changed: about 3 KB, 59 KB/s for one idle client. Now each one is numbered,
// the client acknowledges what it has, and the server sends only what differs from the newest
// state the client acknowledged -- per entity and per field, with what is gone named.
// Quake III's scheme: the base is whatever was acknowledged, not the last snapshot sent, so
// nothing is assumed to have arrived until the client says so. With no acknowledged state
// held -- a new client, a new system, acks that stopped coming -- the snapshot is whole.
//
// Both ends hold the same state exactly, because what is held is what was on the wire:
// entities as integers (a hundredth of a unit, a milliradian, a thousandth of the hull), so a
// change is decided by comparing integers and nothing drifts between the two copies. The
// player's own ship is not quantised: prediction replays inputs on top of it, and a ship
// put back a few hundredths off every snapshot would be corrected every snapshot.

// How much of a system a viewer is told about in full. Everything within `nearRadius` of the
// ship -- or relevant to it: its target, what it holds station on, its order's object -- goes
// at every snapshot to a hundredth of a unit, up to `nearCap` things, nearest first. The rest
// of the system is still there, because the overview and the sensor screen list it, but as a
// coarse far list: positions to `farGrid` units, each thing refreshed once in `farRefresh`
// seconds. The radius is far beyond any weapon or aggression range in the game, so nothing
// that can hurt a player is ever on the far list.
struct Interest
{
    float  nearRadius = 30000.0f;
    int    nearCap = 96;
    double farRefresh = 1.0;
    float  farGrid = 10.0f;
};

// How a client's frames went (#363): sent every few minutes, so that a playtest's server log
// names every machine that played and how it did. The GPU and driver as the driver names
// them, the resolution, the settings that decide what a frame costs, and per phase the median,
// 95th and 99th percentile of the frames in a window. Nothing else about the machine.
struct PerfReport
{
    // update, world, treatment, hud, present, total -- in this order, on the wire too.
    static constexpr int PHASES = 6;
    static constexpr int STATS = 3;  // p50, p95, p99
    std::string          renderer, vendor, version;
    int                  width = 0, height = 0;
    int                  builtLook = 0;
    bool                 treatment = false;
    std::string          theme;
    int                  frames = 0;
    // Hundredths of a millisecond. `gpu` is all zero when the driver gave no timer queries.
    int  cpu[PHASES][STATS] = {};
    int  gpu[PHASES][STATS] = {};
    bool hasGpu = false;
};
std::string EncodePerfReport(const PerfReport& r);
bool        DecodePerfReport(const std::string& s, PerfReport& out);
// The server's log line for a report: `perf: pilot gpu="..." ...`, one line whatever the strings
// held (control characters and quotes in them are replaced), the figures in milliseconds.
std::string PerfLogLine(const std::string& pilot, const PerfReport& r);

// What a client says it has: the number of the newest snapshot it rebuilt. Sent once a frame
// in which one arrived; the server bases the next delta on it.
struct Ack
{
    int snapshot = 0;
};
std::string EncodeAck(const Ack& a);
bool        DecodeAck(const std::string& s, Ack& out);

// What one snapshot left a client holding, and one entity of it; Protocol.cpp's business.
struct SnapshotState;
struct EntityWire;

// The wire form of one system's objects, shared by the encoders of everyone in it (#350).
// What one recipient's snapshot says of an object, every other recipient's says too, so it is
// turned into its wire form once and not once per player in the system -- the cost that grew
// with the square of a crowd. An object unchanged since the last round keeps the very same
// form, which a delta then skips without comparing it. The host keeps one per system with
// anyone in it, and sweeps it once a sending round.
class WireCache
{
public:
    // The wire form of `e` at `grid` (0: exact; a far object's grid otherwise): the one held
    // when it describes `e` as it is, a new one -- held from now on -- when it does not.
    std::shared_ptr<const EntityWire> Of(const EntitySnapshot& e, float grid);
    // Drops what was not asked for since the last sweep: objects that are gone or out of
    // everyone's sight. False when nothing is held any more, so the cache itself can go.
    bool Sweep();

private:
    struct Held
    {
        EntitySnapshot                    from;
        std::shared_ptr<const EntityWire> wire;
        bool                              used = false;
    };
    std::map<std::pair<int, float>, Held> held_;
};

// The server's half, one per connection.
class SnapshotSender
{
public:
    explicit SnapshotSender(Interest interest = Interest{}) : interest_(interest) {}

    // `s` encoded for this client: a delta against the newest state it acknowledged if that is
    // still held, otherwise whole. `relevant` are ids sent in full wherever they are. Cover is
    // not decided here: what `s` does not carry, the client is not told. `wires`, when given,
    // is the system's shared cache: the result is the same, made once for the whole system.
    std::string Encode(const Snapshot& s, const std::set<int>& relevant,
                       WireCache* wires = nullptr);
    // The client has rebuilt snapshot `n`. An older or unknown number is ignored.
    void Acknowledge(int n);
    // The base the last Encode used; 0 -- it was whole.
    int LastBase() const { return lastBase_; }
    // Whether a snapshot is due at `now` (seconds, any steady clock), and if so counts it as
    // sent then (#411). A client that has acknowledged nothing for STALL_AFTER snapshots is
    // not reading -- an agent thinking between tool calls, a link that has stalled -- and is
    // sent one a second until it acknowledges again, rather than twenty that pile up in the
    // send backlog until the connection is dropped. Unacknowledged they would be whole ones
    // too, so the pile grows at full price.
    bool Due(double now);
    // Snapshots sent past the newest acknowledged one.
    int Unacknowledged() const { return next_ - acked_; }

    // How many sent states are held for a late ack: a second and a half at 20 Hz. An ack
    // older than that is answered with a whole snapshot.
    static constexpr size_t HELD = 32;
    // Two seconds of snapshots at 20 Hz without an acknowledgement; then one a second.
    static constexpr int    STALL_AFTER = 40;
    static constexpr double STALLED_INTERVAL = 1.0;

private:
    struct Far
    {
        std::shared_ptr<const EntityWire> wire;  // the entity as last refreshed
        double                            at = 0.0;
    };
    Interest                                            interest_;
    int                                                 next_ = 0;
    int                                                 acked_ = 0;
    int                                                 lastBase_ = 0;
    double                                              lastDue_ = -1e300;
    std::map<int, std::shared_ptr<const SnapshotState>> sent_;
    std::map<int, Far>                                  far_;
};

// The client's half: rebuilds each snapshot onto the state it names.
class SnapshotReceiver
{
public:
    // A snapshot message, whole or a delta. False -- `out` untouched -- for a broken message
    // or a delta against a state not held; the server sends a whole one once the
    // acknowledgements stop moving, so a refusal heals itself.
    bool Decode(const std::string& msg, Snapshot& out);
    // The newest snapshot rebuilt: what to acknowledge. 0 -- none yet.
    int Latest() const { return latest_; }

private:
    int                                                 latest_ = 0;
    std::map<int, std::shared_ptr<const SnapshotState>> held_;
};

// Message type from the "t" field ("cmd"/"snap"/"layout"/"ldelta"/"design"/"galaxy"/
// "universe"/"factions"/"say"/"chat"/"members"); "" —
// broken/unknown. For dispatching incoming transport messages on the client side. Reports the type
// regardless of version, so a mismatch can be diagnosed rather than looking like garbage.
std::string MessageType(const std::string& s);

// Protocol version a message was written with; 0 if it is broken or carries none.
// Use it to tell "the peer speaks a different version" apart from "the message is junk".
int MessageVersion(const std::string& s);

}  // namespace Proto
