# Changelog

What changed in each release of EconSpace, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/) loosely while the game is a prototype -- every 0.x
release may break saves and the wire, and a client plays only on a server of the same release.

A pull request that changes something a player, a host or a bot author would notice adds a line
under **Unreleased**. GitHub also drafts each release's notes from the merged pull requests
([`.github/release.yml`](.github/release.yml)); this file is the short version a person reads.

## [Unreleased]

### Added
- **Start from the game window** to join a server, remember a pilot and address, or host a private local world. Esc opens the session menu after the last window closes. Desktop builds on Windows launch without a console, and chat and the bundled fonts support Cyrillic. Thanks to jaggermeister74 for the launcher, menu and readability suggestions (#432).
- **Low graphics** in Settings → Display uses 2D built objects, caps paint budgets and turns off screen effects and blur. Turn it off to restore your previous settings (#363).
- **Invite codes for allowlisted names.** A line of `allowlist.txt` may be `name code`: the first login under that name (the one that creates the account and sets its secret) must bring the code, so a name that became known cannot be claimed by someone else before the person it was meant for logs in. `allow <name>` on the console or `econserver admin` now makes a code (ten characters, no look-alikes) and prints it; `allow <name> CODE` sets one, `allow <name> -` adds the name alone, and `invites` lists the codes nobody has used yet. `install-server.sh --allow NAME` makes codes too and prints them at the end. Players give theirs once: `econspace connect <host> <port> <name> <secret> --invite CODE` (and `econagent connect ... --invite CODE`). A name with no code on its line works as before, an existing account is never asked, and a wrong code counts like a wrong secret against the retry back-off. The protocol is now version 104 (the Hello gains `invite`).

- The first flight hint names the next control to reach a station, from finding it in Overview to pressing E in docking range. The hint waits while the pilot is manoeuvring, mining or fighting (#7).

### Changed

- **Selected Item** keeps the estimated volley, range, manoeuvres and lock controls together above the scrolling details. On smaller screens the default Overview shortens to leave room for the selection above it (#688).
- The server limits how many messages it handles from one connection in a single pass. Chat, corporation commands, performance reports and acknowledgements now share the action allowance. Bursts of dock changes and corporation edits share disk writes (#675).
- The server limits login attempts per address, keeps places for invited pilots and caps daily log files at 16 MiB. A pilot can create 128 new fits per server run and keep using known designs after that (#675).

### Fixed

- The client and world editor no longer crash on exit on Mesa after drawing a station in 3D (#695).
- The target card shows how much of a volley would land. When a tight orbit outruns the guns, it shows `<1%` for a glancing hit and suggests **Hold**. A destroyed pilot can no longer fire back before respawning, and NPCs stop firing at a pilot as soon as the ship goes down (#685).
- The lone pirate just outside a start flies a Prowler with only the built-in gun. A free Scout can beat it by closing to 100–200 units. Raider gangs farther out still carry railguns (#677).
- Windows: the client, the editor and the server start from a folder whose path has letters outside ASCII (a Cyrillic folder name, say) instead of dying with "Cannot convert character sequence: Illegal byte sequence".

## [0.2.0] - 2026-12-20 "Beacon"

The second playtest build. Combat becomes a system of its own -- locks, range and tracking,
modules on a bar, a capacitor and ammunition -- the world makes its own ore fields and comets,
pilots trade ships, structures and courier work between themselves, and the first ten minutes
were rebuilt from a newcomer's playtest. The protocol, the world save and the generator have all
changed since 0.1: a 0.1 client cannot join, and 0.2 starts on a fresh world.

### Combat and flight
- **Lock before you fire.** Selecting a ship is free and arms nothing; a gun fires at a lock. A lock takes time -- the target's size against your sensors, about two seconds frigate to frigate -- holds one of your ship's lock slots, and is lost out of range. The one you lock is told, by a marker on their instruments. NPCs lock by the same rule. `Tab` cycles targets, `L` locks, `F` arms the guns; econagent has `lock` and `unlock` (#626).
- **Range and tracking decide a hit.** Every gun has an optimal range, a falloff and a tracking speed: a laser is short and quick, a railgun long and slow, and a small fast ship circling close is hard to hit. No dice -- the server works it from both ships' real positions. The overview shows angular speed, the target card an estimated hit chance, and a beam is drawn as strong as it hit (#633).
- **A module bar.** Weapons are modules in slots on one bar, grouped as you like and switched one by one or a group at a time; a cycle that started finishes, and a slot says why it is idle (#645).
- **Energy and ammunition.** One capacitor feeds the lasers and shows beside shields and hull; a slot that cannot pay waits for it. A railgun fires `Ammunition` from the hold and says when it runs dry. Shields start to refill four seconds after the last hit. The Fit tab shows burst and sustained damage, capacitor, recharge and how long the guns last (#657).
- **A safety level.** Green (the default) refuses a criminal lock or attack and names the law you would break; yellow asks, and the same act again within 30 seconds goes ahead; red allows it. In Settings, and a parameter of econagent's `lock` and `attack` (#651).

### Trade between pilots
- **Courier contracts.** Post goods to be carried to another station, with a reward and a collateral; a courier takes them into their hold, puts the collateral up, and is paid on delivery -- or loses the collateral to the poster if the goods do not arrive in time or the ship is lost. The board shows how much of the goods' value the collateral covers and what the NPC freight service would charge, and an untaken contract can be sent by the service instead. Corporations post and carry too (#473).
- Posting a courier contract picks the destination from the stations you know, shows what posting costs out of what you have, and tells each side what they risk (#648).
- Ships and structures go in a trade or an exchange contract: a parked ship (not the one you fly, not the free starter) with its fit and its hold but not its insurance, a structure of yours with its licence and what is owed on it. The Trade and Contracts windows and econagent describe each in full -- hull, fit, hold, worth; a structure's tier, hull, licence, rent owed, and whether the sale moves who holds the system -- and say before anyone accepts why a deal would be refused: the holder would not license the buyer, or the structure is being built, under siege or under attack (#473).

### The first ten minutes
- A lone pirate lurks in the systems one jump out of every start, from the world's own numbers -- shown on the map as `pir 1` -- so a first fight is close to home; the start system itself stays clean (#651). It flies a railgun: the free starter ship alone loses to it, and a laser from the start's shipyard and closing in win it. A cheaper first pirate is next (#677).
- Cargo is counted one way everywhere -- units of a good against the hold's volume -- and units a mission needs are reserved, so selling cannot strand a delivery (#650).
- The HUD's centre lines -- the system plate and NEXT at the top, the dock prompt, the hold line and the flash at the bottom -- stand in the free space between your windows and never cover one (#660, #668).
- The galaxy map gives every star its name and a short line (`sec 0.8 · pir 1`) without labels running into each other; your own star is marked, and hovering a star shows all there is to know about it (#671).
- A station's mining job pays what the ore sells for at that station's market, plus the old reward as its premium, so doing the job never pays less than selling the ore; the offer card and econagent's missions show "market value" beside the reward (#649).
- The start screen says what each start is like -- security, gates, how far the pirates are, the faction's temperament from `factions.json` -- and drops the unexplained colour bar (#649).
- A first launch opens the overview and the NEXT hint only; the hint is drawn over the windows, never under one. Status and Chat open from the menu bar (#649).
- A saved window layout is fitted to the screen it is loaded on, and windows at their default places find room again when the screen or the UI scale changed; the menu bar's buttons shrink to fit rather than lose Settings (#649).
- The centre flash is wrapped on a plate of its own; a map card is measured and never runs off the panel; the market's hangar buttons stack when narrow (#649).
- A criminal waking in a lawful station's clone bay is told why the bay took them in and the docks will not (#649); econagent's `observe` carries the NEXT line (#649).

### World, knowledge and territory
- **See a world event happen.** A large event is announced before it comes -- an omen in the overview and on the target card with its time to arrival -- then the field changes its look through its life: fresh, mature, scattered (#617).
- **Ice and comets.** A comet falls through a system on a track over hours, its tail turned from the star, and can be mined as it passes -- follow it, it moves -- until it sublimates away; a vent wakes on an ice planet and puffs ice for a few days (#617).
- A system's miners work a new field at the pace its size allows and fly to it from the nearest market first, so an event field is no longer stripped a minute after it appears (#654).
- A pilot who logs in hears the day's news: the last 24 hours of the world's news are replayed in chat, each line saying how long ago (#663).
- World events read (#647): every field with a life has a name a pilot can say ("Helios II impact debris", "Helios Belt fragments"), `observe` always lists one however busy the system, "249 left (cap 600)" replaces "0/600 left (holds 249 now)", and the news is also said in chat on a `news` channel that scrolls back and that `econagent`'s `chat` reads.
- The world makes its own ore fields: every hour a live region may see an Impact (a stream of rock strikes a planet and leaves debris on its orbit) or a Collision (two rocks of a belt meet and shed rich fragments), decided from the seed and the clock, paid from the region's ore bank -- a share of what its stations and fleets use, 40% in a centre and 70% on the frontier -- and kept in the save. A new region begins with a day of them already in their stages of life; a large one is seen by everybody, a small one is a signature a scan finds; the news tells what happened, never how much (#617).
- A field of ore can have a life: its cap rises, holds, thins and ends with its age, a pull is slower the thinner it is, ore the cap takes away unmined is lost, and the system's miners work it at the rate of the miner design -- the hold they carry between the field and the market -- never past the shelf's room. An admin places one with the console's `field`; the target panel shows what it holds now and when it disperses (#617).
- A player's finished station (trade, mining, shipyard) has a mission board -- the holder's jobs and work of its own -- and counts against the region's cap on stations, as a faction's does (#438).
- A job nobody takes is filled by the faction's own hauler or patrol after a while, at the same price to its stock (#345).
- Plan jobs are in the chronicle: taken, and done -- a raid or a siege broken is news too (#345).
- A lawful faction pays a bounty on a pirate base going up, to the pilot who destroys it (#345).
- A faction offers pilots to survey the system it means to reach before it sends its own scouts: fly there, scan, and its survey resolves on your report (#345).
- Every pilot has their own map: public charts, their own finds and their corporation's (#443).
- Factions chart what they reach, and first contact reveals native names (#453); native names follow their culture (#448).
- The discoverer names a system and the admin moderates (#459).
- The discoverer can name a system from anywhere: a "Name this system" item in the star's map menu and a button in the map's system info, both dimmed with the reason where naming is refused; the journal says so on discovery; econagent `name_system` takes a system (#513).
- The map remembers what you saw, and when (#457); a region's charts go into the archive and come back with it (#462).
- A corporation holds a system by influence and a claim (#449), and only from next door (#454).
- Building in a faction's space takes a licence, by standing and rent (#456).
- Sell charts to a faction from the map, docked at its station: it pays by what its own picture lacks -- a system it never saw, what was built since its last look, your scanner finds -- and plans on what it bought (#479).
- Rich belts: crystal mined twice as fast, hidden deep in the frontier until your scanner finds them; a find a faction pays for (#346).
- A probe module raises your scanner's power by half per probe (a hidden base takes two passes instead of three); the refit and the agent's view show it (#346).
- A corporation treasury players can fund: any member deposits, the CEO or a director withdraws, and a ledger lists who and what -- the pilots' own acts beside market fees, rent, police and patrol upkeep -- in a Treasury tab and in econagent's corp view (#509).
- Derelict caches: goods hidden deep in the frontier, four scanner passes to find, then searched for their cargo; a find a faction pays for (#346).
- Defences mend by tier: damage below the repair rate does nothing (#450).
- Security settles near its base, and the banner and the map show the same number (#434).

### Law and combat
- PvP under the law: criminal flags and security status (#452).
- Police answer a crime from real forces, by the system's security (#447); security is bought with police, and it matters (#460).
- NPCs and players fight by one combat model: an NPC fires its design's real fit (#463).
- A siege hits as hard as the faction's warships do (#458).
- Factions buy the ships their holdings grow by, at their markets in the region's style, and money limits how many; weapon costs now come from family goods, so refit prices change for players too (#464).

### Corporations and structures
- A corporation keeps its own AI patrols (#465): weighed by sieges, bought, fully set, and unseen members counted (#467).
- Attacks on your structures reach you offline, in your journal (#445).
- Players build outposts and grow them along the chain (#437); outposts keep goods, come apart for every tier and dock corporation mates (#461).
- Factions and players build shipyards by need (#441).
- Jettison goods into a can (1000 units, an hour, only you may add to it), or drag them out into space; a wreck holds every good of the lost ship (#472).
- Licence rent follows the system: a share of what its economy makes in a week (planets, stations, belts), more where it is safe, from 3000 to 30000 cr a week instead of a flat 2000 (#509).
- A licence to build is bought where it is granted -- docked at the holder's station or structure -- and a refused build says who grants it, the price and where to buy. The corporation window lists only the licences held, with Renew; the map shows each system's terms (#509).
- Every NPC station gives a pilot a personal hangar: 100 units free, more rented by the unit at 2 cr per 30 days, with unpaid rent closing it, not emptying it (#472).
- A corporation structure's storage has three divisions (Shared, Stock, Command), each with the lowest role that may view, put and take, set by the CEO or a director (`/corp division`), every take a line in the corporation's journal; every member also has a free hangar there (#472).
- Goods kept in a hangar at another station can be brought to where you are docked by that station's freight office: the quote comes from the route alone (length, how safe), a hostile faction's carries a surcharge, the fee goes to the faction, and the goods are in transit until they arrive (`request_delivery`, a button in the Inventory window); half of what a destroyed structure kept drops into its wreck (#472).
- Goods take room by volume: Iron and Ice 10 a unit, Crystal, Food, Steel and Fuel 5, Ammunition and Repair Paste 2, Circuits and Medicine 1. Holds, storages, hangars and cans are ten times larger, so ore loads are unchanged and refined goods take less room; the inventory window and the market show each good's volume (#472).
- A ship stays where it was left, with a hold of its own: buying or switching ships leaves the one you were flying parked at that dock with what it carries, and you switch to a ship only from where it is parked; the hangar list says where each ship is (#472).
- The inventory window has an Assets tab: everything you keep, place by place (hangars, storage, parked ships and what they carry, goods in transit), with a route button to each system; the agent has `assets` (#472).

### Routes and jobs
- One route planner, with EVE's preferences (shortest, safer, less secure) and waypoints (#440); on the galaxy map with a star menu and favourites (#446).
- A command moves nothing while a standing order flies the ship (#444).
- Supply job cargo is delivered on arrival, and the job says where it goes (#435).
- Escort jobs show their convoy: where it is, where it goes, its ships (#436).

### Security
- The server's untrusted input is fuzzed: the frame reader, every decoder and the login, by libFuzzer targets in `tests/fuzz/` that ClusterFuzzLite runs on pull requests and weekly. The first run found that a client could be ended by one line of JSON with a field of the wrong type; decoders now read such a field as its default (#518).

### The look
- An unstable mouth and a roaming hole are drawn as weather: a small dark throat with a thin uneven rim, one to three torn arms of gas falling in, a lensed sky; no ring, ticks or chevrons. Each hole differs by its seed, and its look is what is left of it -- wide and bright fresh, thin, dim and reddening as it closes (#618).
- The screen treatment no longer leaves a black curved frame or a red and cyan line at the screen's edge (#426).
- Planets are round at any zoom, and their bands end at the limb rather than in a straight edge (#426).
- A planet's orbit line fades out as you close in on the planet, and the system's edge is a HUD line again (#426).
- Ships are never drawn smaller than you can find them, at the zoom a station is flown at (#426).
- Asteroid fields and motherlodes show their rocks on a gallery card and from far away (#426).
- UI polish (#427): the docking prompt sits under the windows; the map opens centred on your neighbourhood and keeps "you are here" off other systems; mission rows say where they go and no longer show internal ids; every distance is formatted one way; one buy button per amount; the window layout is kept per pilot and server, missions and corporation do not reopen at login, and scripted screenshots leave it alone; the chat shows whole lines, the status window fits its content, the map legend scrolls. `econserver admin --world DIR` (the bare directory still works, with a deprecation note).
- Planets, moons, stars, asteroids and nebulae are painted by shaders: coasts, cloud, ice caps, banded gas with storms, cratered rock, molten crust, granulated suns with a corona, gas lit from inside -- seeded, so two of a kind differ; the old compositions stand in where a shader will not compile (#426).
- Built things get a finished surface, prototyped on the trade hub and the scout (#516, design in `documents/built_surfaces.md`): plating fitted to each part, bevelled seams, access panels, radiators that glow, solar cells, glass lit from inside on the night side, nozzles that heat up, lit windows on station decks, grime, wear and scorch -- and a livery by the culture that built it, never its side. Materials can map roles to surfaces (`roles`) and fall back to another (`fallback`).

### Playtest telemetry
- `tools/bench.py` runs fixed scenes (a station, a gate, a battle, a crowd, the HUD) with a frozen clock and prints CPU and GPU time per phase at the 50th, 95th and 99th percentile, with the graphics card's name; reference numbers are in `docs/performance.md` (#363).

- **The client reports how it runs.** Every five minutes, while flying, it times 600 frames and sends the server it plays on its graphics card and driver names, the window size, the built-object look, whether the screen treatment is on, the theme, and the median, 95th and 99th percentile of each phase's CPU and GPU time. The server writes one `perf:` line to its log with the pilot's name; nothing else about the machine is sent and nothing is stored. It is **on by default for the playtest**; **Settings > Share performance data with the server** turns it off. `econagent` sends nothing (#363).

### CI, tooling and docs
- CI runs each test file as its own process, side by side on every core: a full run takes about 45 minutes instead of an hour and a half, and every test file must load what it reads (#673, #656).
- `install-server.sh` in the Linux package installs or updates a server as a service in one step, with optional memory and CPU limits; the hosting guide no longer locks out SSH on a port other than 22 (#674).
- CI: two clients no longer share one output pipe (#451).
- `.gitignore` covers per-machine settings and the rest of a world folder (#470).
- The design for knowledge, territory and law (#439); the top-level documents and design notes brought up to date with `main` (#469, #471); README screenshots from the 0.1 build (#424).
- Releases ship a macOS archive beside Windows and Linux: universal (Apple silicon and Intel), macOS 11 or later, unsigned; every package now carries the world editor (#478).
- OpenSSF Scorecard runs weekly with a README badge; every workflow action is pinned by commit SHA (Dependabot keeps them current) and every workflow declares read-only token permissions (#519).
- A second example bot, `examples/agents/trader_bot.py`: notes markets a gate or two apart and carries the good that pays, fees counted, or says none does; CI runs it beside the miner (#490).

### Fixed
- An agent can leave a station again: econagent's `undock`, and any order given while docked, used to be dropped by the server without a word, so a bot that docked stayed docked. Docked, `undock` runs and any other order is refused with "docked; undock first".
- The server checks what a client could only ask for: a delivery carries real goods that are reserved in the hold and fails if they are gone, an ore job is posted only while the station is short of the ore and pays what the ore costs to source nearby plus the freight quote, never more than buying it here (so buying at the station and handing in cannot profit), a corporation's division rights bind selling, buying and refitting (and the take is journalled), trade amounts are bounded, a hidden cache is as absent as a missing one, a hull is bought only at a shipyard, and a structure is handed over by the rules of a sale. A taken market contract is given back if the mission is not.
- The server never goes down because of one client: a message it cannot handle ends that client's connection only; player text is cut by character, never inside one; and a name is checked again when a new account is created, so two logins cannot both make it (#676).

## [0.1.0] - 2026-10-17 "Anchor"

The first playable build: an early test release for small, invited groups. Windows zip and Linux
tarball; [release notes](https://github.com/HEL3AN/econspace-mmo/releases/tag/v0.1.0).

### Added
- **A world that grows by itself.** Each server generates a galaxy from a seed: civilisation centres to start from, and frontier regions that open over time as the tide rises. Native factions, stations and markets in every new region from the first minute; a mouth into a new region collapses unless someone builds an Anchor on it.
- **Roaming wormholes** with mass and ship-class limits, and a scanner (P) that finds them and hidden pirate bases.
- **An economy.** Ten goods in three tiers produced and consumed by recipe; prices follow stock and distance; NPC haulers carry goods between systems; belts run out and grow back; a 2% fee to the market's owner.
- **Work the world posts.** Faction plans post supply, escort and siege jobs; short markets post delivery contracts priced from the real shortage; convoys live or die by their own strength.
- **Risk.** Losing a ship loses the hull, its fit and its cargo, and the wreck can be looted; insurance per hull; you wake at your home shipyard.
- **Ships and people.** Refits at shipyards and a design library; local chat, private messages, server broadcasts and moderation; corporations with members, roles, a channel and structures that trust the corporation.
- **Agents.** `econagent`, an MCP server: an AI agent connects as a pilot and uses the same verbs as a person.
- **Hosting.** A portable package; `econserver init`, an allowlist and bans, a console and `econserver admin`, backups, a systemd unit and a hosting guide. A client is let in only by a server of the same version with the same data.

### Known limitations
- No macOS package (it builds and passes its tests in CI).
- Traffic is not encrypted; only the login is protected.
- Builds are not code-signed.
- No in-game server browser or connect screen.

[Unreleased]: https://github.com/HEL3AN/econspace-mmo/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/HEL3AN/econspace-mmo/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/HEL3AN/econspace-mmo/releases/tag/v0.1.0
