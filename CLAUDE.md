# CLAUDE.md

Operating context for AI assistants working in this repository. Read
[DECISIONS.md](DECISIONS.md) for the reasoning behind the premises below and
[ARCHITECTURE.md](ARCHITECTURE.md) for how the code fits together.

## What this is

EconSpace is a 2D EVE-like space-sim **MMO** in C++17 on top of raylib. The server owns
the world; the client renders snapshots and sends commands.

## Settled premises — do not re-litigate these

These are decisions, not open questions. Plan on top of them.

- **This is an MMO. Single-player is not a mode.** The client always connects to an
  authoritative server; it cannot even be constructed without a live connection. Never
  treat "works offline too" as a constraint, and never propose designs that preserve
  offline parity. `LocalTransport` survives only as a *test* transport.
- **The look is generated, not drawn** (M6). Objects are lit by the system's own stars,
  shaded by a material, and built from silhouettes described in data, under a screen
  treatment that can be tuned and switched off in game. A hand-made sprite wins where one
  exists; the generator covers everything else, which is what a world players can build
  needs. **Glyphs are no longer the primary look** (#123): they become a sensor screen over
  a fixed grid, which is the one thing they are genuinely good at.
- **Colour in the world view is an art decision, not a faction tag** (#117). Allegiance
  depends on who is looking — the same station is a friend to one player and a target to
  another — so it belongs to the instruments (radar, overview, target panel, sensor view),
  never to the object.
- **AI agents are first-class players** (#42). The game ships its own MCP server,
  `econagent`, written in C++ so the wire protocol stays a single source of truth.
- **A system is a million units across, and you travel by choosing from a list**
  (M9). `SYSTEM_RADIUS` is `1000000` (#159).
  Scale was a hostage of travel time -- one speed meant everything had to be within a
  minute of flying. Warp already exists and is server-authoritative; what was missing is
  the interaction, taken from EVE: the overview is the instrument and a selection carries
  actions. A player who never looks out of the window can still fly the ship. **A million
  and not ten** because positions are `float`: at 1e6 the gap between representable values
  is 0.06 of a unit, at 1e7 it is a whole one and a ship at the edge would jitter.
- **The world is generated, and hand-written content is the exception on top** (M7). The
  server generates from a seed and sends each client the `SystemLayout` it already
  sends, so nothing about the wire changes. The seed is part of the save, and changing the
  generator's rules is a migration.
- **Each server generates a whole world that grows** (#342, chosen 2026-10-11; design in
  `documents/world_generation_v2.md`).
  - **Shape:** no base systems are required. A seed lays out a skeleton of region slots up
    to the admin's cap. Generated civilisation centres are the starts.
  - **Growth:** frontier regions open as the "tide" rises with time, players and
    exploration. A mouth stays only if someone builds an **Anchor** on it.
  - **New regions** are alive from the first minute, with native factions, stations and
    markets.
  - **Wormholes** play three roles: Anchor gates, roaming holes and admin links.
  - **Admin content** comes as validated packs, which are woven in, and as pins.
  - **Factions** are a data registry, not an enum (#355).
  - **Built:** slices S1-S9 (skeleton, centres and starts, the tide and sealing, mouths,
    Anchors, drift and the archive, natives, expeditions, packs, the editor, roaming holes).
    S10, scale to 10,000 systems, is left. The old three hand-written systems survive only
    as the test fixture (`tests/fixtures/world/`); never build on that shape.
- **The game begins when a wormhole opens into an unexplored region.** Nothing beyond it
  has a name until somebody goes there and names it. This is why the generation is honest
  rather than a compromise, and why exploration is an activity rather than map-filling.
  In v2 that moment repeats on every server, each time the tide opens a mouth.
- **The world becomes player-mutable** (#44), and player structures feed the existing
  macro simulation. Players design *types* in the same grammar the generator uses (M8), and
  a design's parts decide what it can do -- the rule that derives a shape from an object's
  components (#137), read in the other direction.
- **Knowledge, territory and law have a decided design, built in slices** (#431,
  `documents/world_knowledge_and_territory.md`): per-pilot and public charts, native names,
  claims, defence without windows, PvP as a crime. Slice 16 sells charts to factions.
  Pilots can trade copies directly and offer them in contracts (#473). Discuss changes to
  pricing and sale history with the owner first (see `documents/player_exchange.md`, section 3).
- **One combat model for NPCs and players, and numbers come from the world** (owner,
  2026-10-22, #463). What differs between an NPC and a player is the fit in data, never a code
  path; a number that stands in for the world (a siege's damage, a pirate's strength) is
  derived from the designs and the simulation, not tuned. NPC fits are to come from the
  living world -- gang, wealth, location -- not one design per role (#464, design first).

## Build and run

```sh
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Debug   # development and tests; first build fetches raylib + nlohmann/json
cmake --build build
ctest --test-dir build --output-on-failure

cmake -S . -B build-release -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release   # playtests, published builds, any FPS measurement
cmake --build build-release

./build/bin/server/econserver.exe host 50800        # authoritative server, this machine only
./build/bin/server/econserver.exe host 50800 --public   # ...reachable from other machines (#187): only names in allowlist.txt beside world.json get in (#400)
./build/bin/server/econserver.exe host 50800 --public --open   # ...and anyone may register (allowlist.txt alone turns the list on for a local server too)
./build/bin/server/econserver.exe host 50800 --centres 4 --random-starts  # a new world's civilisations (1-6, 3 by default); deal starts
./build/bin/server/econserver.exe host 50800 --dev      # ...and honour debug commands such as F1's money (#341)
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2   # account + secret; a new pilot chooses a start
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --start random --dock --shot d.png --frames 900  # ...or is given one, then docks
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --shot f.png --frames 120  # save frame 120, exit (--nohud: world only)
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --perf --frames 240  # CPU+GPU ms per phase to stderr (F9 in game; --notreat, --size W H; --treated puts a shot through the treatment)
python tools/bench.py ./build-release/bin   # fixed scenes (station gate battle crowd hud), a line of JSON each and a table: CPU+GPU p50/p95/p99 per phase, the GPU's name; docs/performance.md (#363)
./build/bin/editor/worldeditor.exe gallery shapes perf frames 200   # the same for the editor (`time T` freezes the clock, `treated` shot)
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --sensor 2000000 --shot s.png  # the sensor screen (V), 2M across
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --theme glass --blur --open settings --click 565 141 60 --shot t.png --frames 90  # a UI theme for one run; a click played into raylib's input on frame 60
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --dock --fit --shot f.png --frames 900  # the hangar's Fit tab, docked
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --dock --open inventory --drag 500 230 900 300 800 0 --shot i.png --frames 830  # a drag held from (500,230) to (900,300) from frame 800 (RELEASE 0: never let go), #472
./build/bin/game/econspace.exe connect 127.0.0.1 50800 pilot hunter2 --open scanner --scan 600 --scan 2600 --shot s.png --frames 4200  # two passes of the scanner (P), #346
./build/bin/editor/worldeditor.exe
./build/bin/editor/worldeditor.exe gallery           # every archetype at once, for tuning a look (F3)
./build/bin/editor/worldeditor.exe gallery shapes    # ...on the shape backend (F2 switches; F10 = screen treatment)
./build/bin/editor/worldeditor.exe gallery shapes settings  # ...with F10's panel open: every shader that failed, by name
./build/bin/editor/worldeditor.exe survey 1 shapes   # a centre and its frontier per seed from 1.., flagged empty/thin/twin (F4)
./build/bin/editor/worldeditor.exe gallery shapes card planet.rocky shot out.png  # save that view and exit; works with the screen off
./build/bin/editor/worldeditor.exe gallery shapes card station.trade_hub seed 3 sockets  # one object of a type, its kit sockets shown ([ ] seed, K sockets)
./build/bin/editor/worldeditor.exe region 7 system r22-2-1   # edit a generated system; Ctrl+S saves the difference as a pin in data/pins.json
./build/bin/editor/worldeditor.exe region 7 map shot r.png   # the first centre as a map, pinned systems ringed (Tab: next region; click a system to edit it)
./build/bin/editor/worldeditor.exe galaxy 7 shot g.png       # every slot of seed 7's skeleton, open or not, pins waiting on unopened ones (F5: system -> region -> galaxy)
./build/bin/editor/worldeditor.exe world build/bin/server slot 14   # a saved world: its log, its regions from their seals; slot N / system ID open one
./build/bin/editor/worldeditor.exe galaxy 7 slot 6 export ithath packs /tmp/packs   # that region as a pack (E on the region map), then opened; validate it with econserver validate
./build/bin/editor/worldeditor.exe newpack outpost           # a region pack begun from one system (editpack ID opens one); each save is read back as the server reads it
./build/bin/editor/worldeditor.exe gallery shapes card ship.player thrusting shot s.png  # ...with its engines lit
./build/bin/editor/worldeditor.exe gallery shapes truescale shot t.png  # every card at one scale, as the panel's True scale

./build/bin/agent/econagent.exe connect 127.0.0.1 50800 agent hunter2  # MCP for an agent

./build/bin/server/econserver.exe hosttest          # server loop smoke test
./build/bin/server/econserver.exe accttest          # account persistence smoke test
./build/bin/server/econserver.exe worldtest         # galaxy persistence + clock
./build/bin/server/econserver.exe ordertest         # standing orders, routes, journal
./build/bin/server/econserver.exe opstest           # init, a live server, console commands through `admin` (#400)
./build/bin/server/econserver.exe host 50800 --max-regions 60 --max-systems 1500   # the cap (#342 S3); stdin: tide | open [region] | hole <system|pilot> [to] | holes | field <system|pilot> <ore> <amount> <hours> | event <kind> <system|pilot> | drift <region> | destroy <name> | pause | resume | allow/deny/ban/unban <name> | rename <system> <name|-> | access | reload | say <text> | mute <name> [min] | unmute <name>
./build/bin/server/econserver.exe regenerate 14     # with the server stopped: reseal region 14 by today's rules, if no player built there
./build/bin/server/econserver.exe validate          # admin packs in data/packs/ and data/pins.json, checked and trial-woven (#342 S7)
./build/bin/server/econserver.exe validate tests/fixtures/packs/helios   # ...one pack, or a directory of them
./build/bin/server/econserver.exe host 50800 --packs tests/fixtures/packs   # a NEW world weaves the packs there instead of data/packs/
./build/bin/server/econserver.exe 5184000 --news    # 24 h of an empty world: its news, each region as it opens and why, the tide hourly
./build/bin/server/econserver.exe 15552000 --news --players 12 --max-regions 9 --rules r.json   # 72 h with pilots, at a cap: mouths, Anchors, drift, the archive (#342 S4)
./build/bin/server/econserver.exe galaxydump 8     # the galaxy seed 8 makes -- skeleton, starts, regions -- as JSON (never saved)
./build/bin/server/econserver.exe regiondump 8     # ...one region of it, the first centre unless a slot is named
./build/bin/server/econserver.exe galaxydump 8 0 4 --cap 100  # its skeleton of slots, and the regions of slots 0 and 4 (#342)
./build/bin/server/econserver.exe macrobench 1000  # cost per tick/pass with a 1000-system region, nobody on (#295)
./build/bin/server/econserver.exe netbench 50 250  # per-player cost: that many pilots in one system, snapshots encoded for each (#350)
```

```sh
cmake --build build-release --target dist   # build-release/econspace-0.1.0-anchor-windows.zip (...-linux.tar.gz): client, server, agent, data/ in one folder
./econserver.exe --version                   # "EconSpace 0.1 Anchor (0.1.0)": project(VERSION) + ECON_CODENAMES in CMakeLists.txt (#400)
./econserver.exe host 50800 --data D:/econ/data   # any binary: data/ from elsewhere (else beside the exe, or one level up)
```

**Data is found at runtime** (#399, `core/DataDir.h`): `--data <dir>`, else `ECONSPACE_DATA`,
else the source `data/` while a non-Release binary runs from its own build tree (so the game reads
what the editor just wrote, no rebuild), else `data/` beside the executable or one level up. Every
binary logs its choice to stderr. The build copies `data/` beside each executable, and the `dist`
target installs the `dist` component (`cmake --install build-release --component dist --prefix X`)
and zips it: copy that folder anywhere and it runs. Release binaries carry no source path
(`-DECON_DEV_DATA=OFF` by default there).

**Two builds, two jobs** (owner, 2026-10-10). `build/` is Debug: development, tests, screenshots
and debugging -- asserts on, symbols in. `build-release/` is Release (`-O3`): playtests, builds
published on GitHub, and **every performance number** -- an unoptimized build is two to five times
slower and points at the wrong costs (#296). A build with no `CMAKE_BUILD_TYPE` is neither: no
optimisation and no symbols, so always name one.

**CI on a pull request is the quick gate** (owner, 2026-11-24): Formatting and Linux (GCC) --
build, every test, the agent bots -- in about a quarter of an hour; Linux (GCC) is the required
check. Windows, macOS and the sanitizers run after the merge, on every push to main, and in a
release. So build and run the tests on Windows locally before pushing (the tests a change
touches, not the whole suite each time), and when a change is risky for one platform or for
memory -- the wire, saves, threads, raw buffers -- run everything on the branch first with
`gh workflow run build.yml --ref <branch>`. A red main after a merge is the merging agent's to
fix first.

Windows/MinGW and Linux/GCC, both built by CI (#12). The transport picks winsock or
Berkeley sockets at compile time; `ws2_32` is linked only on Windows. On Windows, close a
running executable before rebuilding — it will not let you overwrite it. On Linux the
binaries have no `.exe` suffix.

## Structure and rules

CMake targets: **`engine`** (static library — world, entities, factions, UI, render),
**`netproto`** (the wire protocol and transport, compiled once and linked by everything
that speaks it), the client **`econspace`**, the server **`econserver`**, the MCP bridge
**`econagent`**, and **`worldeditor`**. **`engine` must never depend on any of them.**

- **A new feature extends what is already built; it never stands beside it** (owner,
  2026-10-22). Before adding a component, find the one the feature belongs to and grow it:
  an attack notice is an entry in the pilot's journal and the corporation's record, not a
  notices store; a pilot's knowledge generalises the account's `scanned`, not a second set;
  a rule's number goes in `data/world_rules.json`; a verb is a `Proto::Act` struct (an `Action`) or a `CorpAct`; `Command` is only the per-tick input; what a
  player sees reaches econagent's `observe` too. A PR that adds a new type, store, window or
  message says why no existing one could carry it. Weigh a design against how comparable
  games (EVE first) solve it, then fit it to this game's premises above.
- Authority lives in `Simulation` (`src/game/sim/`), on a fixed `1/60` tick. The client
  never mutates authoritative state.
- The world is data, and generated: nothing hand-written is required (#342). `data/factions.json`,
  `data/archetypes.json` and `data/pins.json` are read; the hand-written format
  (`universe.json`, `systems/*.json`) is the editor's, the test fixture's
  (`tests/fixtures/world/`) and the admin packs'. The editor writes exactly the format the
  runtime reads — keep it that way.
- Follow [CONVENTIONS.md](CONVENTIONS.md): types and methods `PascalCase`, class fields
  `camelCase_`, formatting per `.clang-format`.
- Everything in the repository — code, comments, docs, commit messages — is in **English**.
- **The repository is public: no local paths and nothing about the machine** in code, docs,
  commit messages, PR or issue text (owner, 2026-11-21). A squash merge copies the PR body
  into the commit on `main`, where it cannot be taken back. Describe what a screenshot shows
  or upload the image; keep output files inside your own worktree, and never create folders
  elsewhere on the disk, such as in the user's profile.
- The build runs `-Wall -Wextra` and stays warning-clean for our code. Keep it that way.
- Add new `.cpp` files to the correct CMake target.

## Things that will trip you up

- **Never keep a pointer into a returned index.** `KnownUniverse()`, `KnownUniverseFor()`,
  `Actions::For()` and their kind return a vector by value; `const auto* si = Find(sim.KnownUniverseFor(s), id)`
  points into a temporary that is gone by the next line. Copy the vector to a local first. It
  passes on MinGW and fails only under ASan or GCC with garbage values, and three PRs in one
  night (#437, #443, #453) tripped on it.
- **A standing hold is the one place prediction tolerates a difference** (#157). Orbit and
  keep-at-range follow something that *moves*, so the step is told where the target is:
  the server from the live entity, the client from its interpolated proxy. The two differ
  by the render delay, deliberately — a hold is a slow control loop aiming at a ring
  hundreds of units across and cannot see it. Nothing that decides a hit is ever computed
  from an interpolated position.
- **`Sim::StepPlayerShip` (`sim/PlayerStep.h`) has two callers on purpose** — the server
  applies it authoritatively, the client applies it to predict its own ship and to replay
  unacknowledged inputs. Changing it changes both sides at once, which is the point:
  prediction breaks the moment they compute different results from the same input. The
  client does not link `Simulation` at all.
- **A warp is decided by whoever orders it, then only flown** (#160). Its speed comes from
  the ship's own velocity and what is left of the path -- multiplication per fixed tick,
  no `exp()`, so two compilers agree -- and its bend around a star or a planet
  (`sim/WarpPath.h`) travels in the command and in the snapshot. Anything a warp needs that
  a snapshot does not carry is a prediction that will be wrong at 250 000 units a second.
- **The region is generated, and the generator must give the same answer everywhere**
  (#140). `src/engine/gen/` writes the same JSON the loaders read, from a seed saved in
  `world.json`. So: randomness only from
  `Gen::Rng` keyed by *what* is generated (never by order), no `sin`/`cos`/`exp`, no
  `std::` distributions, no unordered containers. A region fills a slot of the galaxy's
  skeleton and every key starts from (seed, slot) (#342), so what is in it never depends on
  which other regions opened first. Golden hashes in `gen_tests.cpp` (the skeleton, and a
  region per slot) run on three compilers in CI; when a rule changes the output, bump
  `Gen::GENERATOR_VERSION` (regions) or `Gen::SKELETON_VERSION` (the skeleton).
- **A region is sealed the moment it opens** (#342 S3). The world is its seed plus the
  opening log in `world.json`; each region in the log is written as generated to
  `regions/<slot>.json` beside it and read from there from then on, so new region rules
  change only regions opened later and a world of older rules still loads. The skeleton is
  never sealed: a world of other skeleton rules is refused. Regions open while the server
  runs (the tide, `Simulation_Tide.cpp`, rules in `data/world_rules.json`): the host sends
  the galaxy index before the delta that adds the wormhole. `econserver regenerate <slot>`
  (server stopped) reseals one with no player structures.
- **A mouth's state is the opening log's, and its gates are dressed from it** (#342 S4).
  A tide-opened region is `unstable` until an Anchor (a structure, blueprint `anchor`) is
  finished at it, then `anchored`; unanchored it collapses after `mouthHours` and is
  `drifted` -- in the galaxy, cut off -- until the next mouth from its parent finds it.
  The gates are never in `changes`: they come from the documents and are dressed (look,
  name, `closesAt`) when a system is built and whenever the state changes, with a
  LayoutDelta, and a collapse cuts the link and both gates. At the cap a region nobody
  visits drifts away into the archive (`regions/archive-<id>.json`) and may come back,
  decayed, into another slot (`Simulation_Drift.cpp`).
- **An admin pack is woven once, into a new world** (#342 S7, `gen/Pack.h`). A region pack
  takes a free slot beside an open region, its systems renamed `r<slot>-<depth>-<k>`, and is
  sealed like any region; a system pack is sealed inside the region it replaced a system of.
  `world.json` records each pack's hash, so a pack edited later is named on startup and never
  woven again -- player structures already stand on its gates. A bad pack stops a new world
  with every problem listed; `econserver validate` says the same without running one.

- **The map is each pilot's own** (#431, `documents/world_knowledge_and_territory.md`). A pilot
  knows the public charts (`SystemAggregate::publicChart`: centres, and what a faction charted,
  `chartedBy`), their own (`"system:<id>"` keys in `ClientSession::known`, beside their scans,
  saved in the account) and their corporation's (`Corps::Corp::charts`, in corps.json, so an
  offline member's finds stay shared). The index and the
  galaxy statistics are cut per session (`KnownUniverseFor`, `GalaxyStateFor`), built only when
  `KnowledgeKey` changes; never send one map to everyone. A route order searches only the
  pilot's map. A first ship in sets `discoverer` but charts the system for that pilot alone.
  Wherever a faction *reaches* a system (survey, move, siege, site, claim, convoy, Anchor) it
  calls `ChartBy`, cold or hot: public, and if nobody from outside was there, first contact --
  the natives' name or the faction's `ChartedName` goes into `givenName` and nobody renames it.
  A pilot is the discoverer only where no faction came first. Restoring charts from a save is
  `MarkCharted`, never `ChartBy`, or every load would make contact again. A region that drifts
  into the archive takes its charts with it as `a<archive>:<id>`, and back under its new ids,
  outdated (slice 15): rename charts only through `RenameCharts`, whose log in world.json is
  what reads an offline account (`chartRenames`) through the renamings it missed.
- **What has a `signature` is hidden per pilot** (#346, #342 S9). A roaming hole's ends and a
  hidden base are left out of a pilot's layout and deltas (`Simulation::BuildLayoutFor`,
  `ForSession`) until their scan resolves them; the find is the account's (`scanned`). A
  reveal is a delta of that pilot's own with the system's revision bumped -- so take it
  (`TakeRevealDeltas`) right after the shared deltas, never between a change and its delta.
  Anything that lists a system's objects for a player goes through that filter; a roaming
  hole is never in `universe_.links`, only in a pilot's own index and routes.
- **`econagent` owns stdout.** It is the JSON-RPC channel; one stray `printf` or raylib
  trace on it corrupts the stream and the client reports a parse error rather than the
  line that caused it. All diagnostics go to stderr, and raylib's logger is redirected
  there explicitly — this bit on the first end-to-end run.
- **A release is a tag, and the version lives in `CMakeLists.txt`** (#400). `project(EconSpace
  VERSION x.y.z)` plus the `ECON_CODENAMES` table make `core/Version.h`; tag `v<that number>`
  and `release.yml` builds, tests and opens a *draft* release (a tag that disagrees stops it).
  A client is let in only by a server of the same number reading the same shared data files
  (`Compat::SharedFiles`); adding a file both sides must agree on means adding it there.
- **Bump `PROTO_VERSION` when a message changes meaning.** Decoding is deliberately
  permissive per field, so without a version bump an older peer silently reads defaults
  instead of failing.
- **The static world changes only through `Simulation`, and a `LayoutDelta` says so** (#38).
  `SystemLayout` is sent when a client enters a system; after that, `AddStatic`,
  `RemoveStatic` and `MarkStaticChanged` are the only ways a station, belt, nebula or wreck
  appears, goes or changes, and the host sends the delta before any snapshot that reflects
  it -- a client never sees a snapshot about an object it has not been told exists. Stars,
  planets and gates are refused: moons find their planet by position and gates are the
  route graph. Changes persist in `world.json` under stable keys (list, name, nth; `+N` for
  added objects) and are reapplied on load (#286).
- **Saves carry a schema version and refuse a newer one** (#20). Field-by-field defaults
  are right for a message from a peer and wrong for a save: a file from a later build would
  load as a plausible-looking wrong account and then be written back over the real one. A
  world file from the future stops the server; an account file from the future lets the
  player in with a fresh account and is never saved over. Bump `Save::WORLD_VERSION` /
  `Save::ACCOUNT_VERSION` when a field changes meaning — adding one an older reader can
  ignore does not need a bump. A save is written with `Save::WriteFileAtomic` (beside the
  file, then renamed over it, older copies kept as `.bakN`), and a *damaged* file is not
  "no file" (#341): a damaged world stops the server, a damaged account refuses its login.
- **Accounts belong to a world** (#392). They are kept in `accounts/` beside `world.json`
  (`Host::AccountsDir`); files left beside the executable by older builds are moved in at
  start, never over one already there. `world.json` carries a `worldId` made when the world
  is first saved, and each account is stamped with it: a pilot from another world keeps
  money, skills and ships but not their place or missions, and is offered a start. System
  ids repeat from seed to seed, so without the stamp a place would be a different system
  under the same name. An unstamped account belongs to whichever world loads it.
- **A login is a challenge and an answer, not a name** (#106). The server sends a nonce
  and the salt; the client replies with `H(nonce ‖ H(salt ‖ secret))`, so the secret itself
  never crosses the wire after the account is created. There is no transport encryption, so
  that is the only thing protected — and a wrong answer ends the connection, which is what
  keeps guessing expensive.
- **One account, one session** (#105). A second `Hello` for a name that is already playing
  displaces the earlier connection: its account is saved first, then it is told why with a
  `Bye` and dropped. `Bye` is the only way the server can end something on purpose and say
  so — dropping the socket is indistinguishable from a crash — so a future refusal (#106)
  belongs on that message too.
- **Who may come in is two text files beside `world.json`** (#400). `allowlist.txt` is checked
  when the server is `--public` or the file exists, unless `--open`; `bans.txt` always. A
  refused name gets a `Bye` before any challenge, so it cannot create its account either, and
  a change (console or editor, re-read every two seconds) takes whoever it now refuses off the
  server. Nonces and salts come from the OS generator (`net/OsRandom`), never a seeded PRNG.
- **A hosting server logs through `Log::Printf`, not `printf`** (#400). It goes to stderr with
  an ISO UTC time on every line, plus a `metrics:` line a minute; the same helpers print plain
  to stdout in the batch run and the self-tests.
- **The transport enforces its own limits** (#14). A frame length is four bytes the peer
  chose, so `TcpConnection` caps it and drops the connection rather than buffering; the
  send backlog is capped the same way. The host grants each client a budget of player
  ticks, because one command is one tick of movement and a client that sends faster than
  the simulation runs would simply move faster than everyone else. The server's side is
  tighter (64 KB frames, 1 MB backlog), and `Host::Gate` limits connections in all and per
  address, new accounts per address per hour, and retries after a wrong secret (#341).
  A client that stops acknowledging snapshots is sent one a second, and none while a
  quarter of the backlog is unsent, so a stalled reader is slowed rather than dropped
  (#411); econagent pumps its connection from a thread between tool calls for the same reason.
- **A system nobody is in has no NPC ships** (#295). A system is hot while a player is in it
  and for `Simulation::COOL_AFTER` after the last one leaves; every other system is cold and
  keeps its ships as numbers, advanced by the coarse pass. Entering warms it from those
  numbers before the first snapshot. So a test about ships, combat or per-tick agents in a
  system no session is in must call `SetAllHot(true)` or `Warm` first, and per-tick calls
  such as `StepSystemAgents` do nothing there -- use `MaintainWorld` for what the world does
  on its own. Ships above what a system keeps leave for a neighbour that lacks them
  (`StepMigration`): a migrant is taken off the source's count when it sets out and is counted
  nowhere until it arrives, and a ship turning for the gate (`NpcShip::IsLeaving`) is not
  the system's -- a recount that counted it would read its going as a loss.
- **A siege is arithmetic, and its warships only show it** (#295). The outpost's damage and
  both sides' losses come from the coarse pass in a hot system as in a cold one; the
  `Warship` NPCs a hot system shows hold fire on other NPCs and are not shot by stations, and
  their beams at the outpost take nothing off. A player shooting one down (or the outpost) is
  the one thing that changes a siege's course. Let them fight NPCs and a watched siege goes
  differently from an unwatched one. A siege's force is *lent* by holdings within reach and
  counted nowhere while it travels: `Plan::lent` is what each holding is short of (it does not
  regrow it) until a `Return` plan brings the survivors home. Moving presence without a plan
  that says where it is creates or destroys ships. A finished structure mends at its
  blueprint tier's rate (#431 D1) as f(time) from the instant its damage was set
  (`Structure::GetDamage(now)`), so fire below the rate does nothing, hot or cold; only an
  unsupplied faction outpost stops mending, and upkeep decays it instead. What a besieger
  takes off a wall is its faction's warship design's guns (`Simulation::WarshipDps`, from
  `Ships::WarshipDps` in `core/Fitting`: the volley a player's ship of that hull and fit
  fires, at the player cooldown), never a number in a rules file (owner, 2026-10-22); the
  planner and the pass both read it, so a refit of the doctrine's warship moves every siege.
  The volley's damage types (`Plan::mix`, saved) meet the wall's layers -- a tier's `armour` in
  blueprints.json -- through `Structure::StrikeWith` and `Blueprints::WallEffect` (#557).
  A wall is measured in a reference fleet's guns, not in points (#568): `siege.reference` and a
  blueprint's `holds` give `hull`, a tier's `mendShips` its mending, so one yardstick serves every
  owner and a refit of the reference design rescales all walls; an outpost holds an hour, a
  station four. The defender answers: its holdings in reach lend relief when the besiegers
  arrive (`Plan::relief`), and the ship-against-ship attrition is typed by the fleets' mixes.
- **NPCs and players fight by one model** (owner, 2026-10-22, #186). An NPC's guns and hull
  are its design's as a player's ship of it has them (`Ships::Stats::volley`, `combatHull`),
  fired at `Ships::PLAYER_FIRE_INTERVAL` from `Sim::PLAYER_WEAPON_RANGE`; only the shields are
  a player ship's alone. What a cold system's fights and a siege's attrition cost each side is
  the other's dps over its own hull, from the same designs (`Simulation::FighterOf`, i.e.
  `Ships::RoleFighter`); the rates in code and `attrition` in blueprints.json are how often
  ships meet, never what a gun does. A pirate too strong or too weak for a new pilot is a
  change to its fit in `data/ships.json`, never a multiplier. A station is not a design: its
  guns are its archetype's `defensive.damage` a second.
- **A gun fires at a lock, and a lock is the one commitment** (#619, `documents/combat_and_flight.md`
  3.1, slice 1). Selecting is free and arms nothing (`Command::targetId` is only what the server tells
  the pilot of in full); `Act::Lock`/`Unlock`/`SetActive`/`Fire` are verbs, applied by
  `Simulation::ApplyAction`, and `StepPlayerFire` is given `ClientSession::HeldTarget()` -- the
  active lock once it is held -- by every caller. A lock takes `Ships::LockTime` (the target's size,
  the sensors' `scanRes`, numbers in `ships.json` `rules`), holds one of `Stats::locks` slots, is
  lost out of `lockRange` past a grace, and is shown to the one locked (`PlayerView::lockedBy`, a
  marker on the instruments, never on the object). NPCs run the same `Ships::Lock` timer in
  `StepNpcCombat`; a test that has an NPC shoot must give it a formed lock
  (`npc.TargetLock().Begin(id, 0)`) or step it for the lock time. The host steps a pilot's locks
  once a world tick (`StepPlayerLocks`) after the order, so a test of an `Attack` order calls it too.
  **One hit rule, a number per gun** (slice 2): `Ships::Gunnery` (`core/Gunnery.h`) scales each gun's
  damage by `0.5^(over optimal / falloff)` times `0.5^((omega / tracking) * (signatureRes / size))^2`,
  from both ships' *server* positions and velocities -- no dice, never an interpolated proxy. A gun's
  aim is its module's `gun` in `ships.json` (the base gun's is in `rules`); a design's guns are
  `Stats::guns`, summing to `volley`, so `Ships::Dps` and every siege, patrol and cold-pass fight
  stay at quality 1 (a stationary target at optimal range). The client's hit figure and the
  overview's rad/s are estimates from the interpolated snapshot; the beam is drawn from the
  server's `FireEvent::quality`.
  **Modules are slots with one runtime** (slice 3): a design lists its active modules
  (`Stats::modules`, base gun first, one per fitted count; `kind` weapon/repair/hardener/sensor/
  utility, derived for guns and the mining laser, said in data for the rest) and
  `Ships::ModuleRuntime` (`core/Modules.h`) holds on/group/cycle/why per slot for a session
  (`ClientSession::Mods()`, rebuilt when the design changes) and an `NpcShip` alike. **A cycle
  completes**: off only stops the next run. A weapon fires when on, between runs and the lock is
  inside *its own* reach (`FireReady`), all the guns that fire in a tick as one shot of the hit
  rule. The verb is `Act::Module` (`ApplyModule`: a slot, a group, or regroup a slot; `Act::Fire`
  stays the master switch); groups are kept per design id in the account (`moduleGroups`), so
  they ride with the design library. Every weapon cycles at `PLAYER_FIRE_INTERVAL`, so `Dps`,
  sieges and the cold pass are unchanged; a module's `energy` is carried and spent nowhere until
  slice 4, and repair/hardener/sensor have no effect until slice 6.
- **Per-player state lives in `ClientSession`, not in `Simulation`** (#3). The ship, the
  account, the missions, the standing order and the event journal belong to a session, and
  every player verb takes the session it acts for. There is no "active system" either: a
  session carries the system it is in, and every system is stepped the same way. Anything
  reintroduced as a member of `Simulation` is shared by every player on the server.
- **A planet and what orbits it are placed by the world clock** (#210). `Orbits::Place`
  puts every planet at `f(world time)` and every satellite (an object with `orbits`) at its
  planet plus a turning offset; nothing integrates them per tick. A satellite is in every
  snapshot like a planet, so the client needs nothing new, and an order approaching one
  is re-aimed after the drop-out because the target has moved since it was issued. Within
  `Orders::CHASE_WITHIN` the re-aim is a follow hold, never another warp (#377): a warp
  goes to a fixed point, and re-warping at a station doing 100 u/s landed short for ever.
- **A field with a life is `f(age) - taken`** (#617). `AsteroidField::OreAt(now)` is the cap its
  curve gives at its age less what anyone took; the saved state is `taken`, and the curve is
  copied from `world_rules.json` `fields` at birth so a tuned rule never touches one alive.
  It is a static added and removed only through `AddStatic`/`RemoveStatic`, and ended by
  `StructureSchedule`. Ore the cap takes unmined is *dispersed* (a sink, `Market::Flow`); the
  coarse pass's crews take an absolute rate from the miner design (`Simulation::WorkFields`),
  not a share of what is left, and only while the shelf has room, never faster than the cap over the
  curve's rich phase (`CrewPace`) and not before the leg from the nearest market (#654). `fleetbench`
  prints the flows.
- **The world's events leave fields, from a bank, decided once** (#617, `Simulation_Events.cpp`,
  kinds in `data/events.json`, rules in `world_rules.json` `events`). Per epoch and live region
  `Gen::Key(seed, EVENT_KEY, epoch, slot)` says whether, what, where and how big; a *birth* is
  saved in `world.json` `fields` until the clock reaches it, then the field is a static like any
  other. A region may spend only its **ore bank** (a share of the need `Gen::OreNeed` counts, the
  belts being sized to the rest), capped at `bankHours` of flow; an Impact is paid from it, a
  Collision moves a belt's ore and makes none. A region that opens is pre-rolled with the same
  keys. Both default to inert (no chance, no kinds), so a world of files has none. A rule change
  does not touch a field alive: its curve and life are copied at birth.
  **An event is seen in three looks of one static** (#617 slice 3): an omen (`arriving`: placed
  before `t0`, a satellite falling in by `Orbit::arriveAt`, f(time)), then at each boundary of its
  own curve `SyncFieldLook` gives it the archetype for its stretch (`fresh`, `mature`,
  `scattered`: a `phase` the archetype carries, named per kind in `events.json`) through
  `MarkStaticChanged`. Nothing about the look is on the wire; the client reads the phase off the
  archetype. The news and journal line are told at the moment, not at the omen.
- **A comet is a field on a track, and a track is a line the clock decides** (#617 slice 4).
  `Entity::GetTrack()` is `from + vel * (now - at)`; `Orbits::Place` puts it, the snapshot carries
  it as it carries a satellite, and nothing is integrated. A field's name comes from the kind's
  `title` through `FieldEvents::TitleOf` and an omen's arrival time from the layout's
  `completesAt`; a vent runs its curve in cycles (`FieldCurve::period`), `taken` being of one
  cycle (`takenCycle`).
- **A cycle is paid for, from one capacitor and the hold** (#619 slice 4,
  `documents/combat_and_flight.md`, "Slice 4 as built"). `Ships::ModuleRuntime` keeps the capacitor
  (`Stats::energy`, `recharge`, from `rules` and parts that `provide` them) for a pilot's ship and
  an NPC's alike; a module's `energy` is spent when a cycle begins and a gun that cannot pay waits
  with `Why::NoEnergy`. A weapon's `ammo` is a good fired from the pilot's *hold* (`FireReady`
  loads a unit's `rounds`); an NPC's is its faction's stock, counted by the macro simulation and
  never per shot. **The dps a siege or a cold fight reckons is `Ships::Dps` = `Stats::sustained`**,
  what the capacitor keeps up -- never a hand-set multiplier -- and every stock design is inside its
  capacitor's means, so a new gun or reactor in data must keep that true (a test pins it). The
  shield is derived (`rules.shield` plus `hull.shield`) and refills only `shieldDelay` after a hit;
  the wait rides in the snapshot (`shw`) so prediction (`Ship::Update`, which both sides run) agrees.
- **Anything that moves is `f(time, seed)`** (#136), never integrated per frame. A part
  whose angle accumulated would drift between clients and two players would see the same
  station turned differently; as written nothing about motion crosses the wire. The turn is
  wrapped, because a float counting degrees for a week has no precision left.
- **An object is a composition, and it is written in data** (#122). Seven primitives with
  roles, offsets, rotational `repeat` and bilateral `mirror` -- different symmetries, and
  using `repeat: 2` for a pair of wings puts the second one in front of the nose. The
  vocabulary is narrow on purpose: an open-ended set of arbitrary shapes reads as
  programmer art. An unknown form is a **load error**, not a skipped part -- and so is an
  unknown *field*, in a part or anywhere else in an archetype (#191): read with
  `value(key, default)`, a misspelling is indistinguishable from an absence.
- **A planet's surface is on the sphere** (#166). A part with `lat`/`lon` is projected:
  carried across the face by the planet's turn, foreshortened at the limb, hidden round
  the back, and lit as the body rather than as itself. A `band` is the visible part of a
  latitude strip, solved exactly per screen column, so it never needs clipping. Turning a
  feature about the disc's centre like a wheel -- what surfaces did before -- is not what
  a planet does.
- **A material is bound per part, not per object** (#135). One sphere at the centre is the
  truth about a planet and a lie about a station. An elongated part is lit as a cylinder
  from `item.axis`; without that, an arm two radii long gets a bright band across its
  middle and both ends in shadow.
- **A material is a shader plus bindings, and an object never knows either** (#121). An
  archetype names a material; a material maps uniform names to sources -- a field of the
  `Render::Item`, the scene's light, the clock, or a constant. The backend resolves them
  per item. Unlike a screen-treatment pass, an **unknown source is a load error**: losing a
  pass makes the picture plainer, losing a uniform makes a material draw something actively
  wrong and do it silently.
- **A shader failing is a runtime fact, not a build error** (#120). Whether one compiles
  depends on the player's driver. `Render::Treatment` drops the pass, says why in the
  settings screen as well as the log, and keeps playing; with no passes at all it draws
  straight to the screen. Never make the game require a shader — the server and the tests
  load none, and there is no GPU on a CI runner, so nothing about the chain is covered by
  a test except `TreatmentConfig`, which is why that half is a separate file.
- **A light is a property of an object, not of a system** (#119). Anything whose archetype
  has a `light` lights the system it is in, so two stars work and a beacon a player builds
  needs no renderer change. The falloff reaches **zero** at the radius on purpose — an
  inverse square never does, and a star on the far side of a system would then decide which
  way something near you is lit. An empty light list means *unlit*, which is full colour,
  not black; every caller that draws straight into a backend must state its own lighting,
  because a backend keeps the last one it was given.
- **Entities no longer draw themselves.** `Entity::Draw()` is gone; an entity returns a
  `Render::Item` from `Describe()` and a backend draws it (#35). Adding a shape means
  editing a backend, not a class. What an object *looks like* (glyph, sprite, colour,
  layer) and what it *can do* (components) both come from `data/archetypes.json` — a new
  kind of object needs no new C++ at all.
- **The mouse has one owner per frame** (#297). `Ui::Desk` hit-tests every window, screen
  and popup by layer and z-order and picks one; everything else is told so through
  `Ui::Frame` or `Ui::MouseScope`. A widget that reads `IsMouseButtonPressed` against its
  own rectangle reacts to clicks meant for the window in front of it -- use
  `Ui::MouseOver`/`MousePressed` or the frame's `Hovered`/`Pressed`. Esc is the desk's too:
  a new window or screen is registered with an `EscRule`, not added to a hand-written chain.
- **A faction is a registry entry, not an enum** (#355). `FactionId` is an index into the
  registry `data/factions.json` fills and a generated region or a pack extends at runtime,
  so it means nothing outside the process: saves and the wire name a faction by its string
  id (`Factions::Id`). The code names no faction -- who owns what nobody owns, who the
  pirates are, whose police patrol a lawless system are `roles` in the file. Store a value
  per faction in `PerFaction<T>` and iterate `Factions::All()`.
- **A player corporation is not a faction** (#347). It has its own registry
  (`sim/Corporation.h`, saved as `corps.json` beside the world), is named by a string id and
  shown by its ticker. Standings stay each pilot's own. What a corporation shares is trust:
  a member's armed structures never fire first on a member and guard members' ships, and
  the CEO and directors set members' rules of engagement. Its verbs are a `CorpAct`, not a
  `Command`, and they are answered with a chat notice.
- **One side holds a system: a faction or a corporation** (#431 slice 5,
  `Simulation_Territory.cpp`). A corporation holds one with the most influence (its members'
  structures by tier, `world_rules.json` → `influence`) and a claim (a finished outpost or
  above), held for `ContestPasses()`; then `agg.holderCorp` is its id and `claimed` is false,
  so no faction's garrison, income or law is there. The faction rule in `StepControl` skips
  such a system; `StepClaims` contests it. A market's fee is `FeeAt`'s: the holder's tax, or
  the market's owner (a player's market pays its owner's corporation or the pilot, #438).
  A held system is besieged or claimed only from next door (#431 D3, `FrontOpen(system, side)`,
  side = a faction's `InfluenceMap::Key` or a corporation's id): a gate neighbour the side or a
  faction's ally holds, or nobody's. The faction siege planner, the Anchor siege, `StepControl`
  and `StepClaims` all read it; a ship's guns never do. Roaming holes are not neighbours, so
  they open no front.
- **Building in a held system takes a licence** (#431 slice 6, `Simulation_Territory.cpp`).
  `LicenceHolder` is the holder corporation or a lawful faction (not the unaffiliated); the
  party is the owner's corporation or the pilot (`PartyOf`). Leave is a standing (a
  corporation's = its members' summed) or the holder corporation's docking policy; the rent
  (`world_rules.json` → `licences`) is kept on `Corps::Corp::licences` or the pilot's
  `OwnerBook`, in world time, and taken in the coarse pass from the treasury or the pilot's
  money -- offline, within the money noted when last on. A structure's `LicenceState` is
  derived each pass (`RefreshLicences`), never saved: `Trespass` makes `LawOver` lawless and
  puts it in `SystemState::trespass`, which `Think` may besiege (`Plan::evicting`). A player
  structure found without a licence gets one asked from now, i.e. a grace day, not trespass.
- **A corporation's patrol is presence, and its guards are no faction's** (#431 slice 12,
  `Simulation_Patrols.cpp`). `Corps::Patrol` (corps.json) is what officers set; what stands
  there is `SystemAggregate::patrols[corp]` (world.json), paid and regrown by `StepPatrols`
  each macro pass, lost in `ColdLosses` and a siege's attrition by the design's `Fighter`, and
  flown hot as `NpcRole::Guard` ships by `FieldPatrols` (shot down = taken off the number).
  A guard's fights are `GuardHunts`/`GuardEngages`, never the faction matrix: never a member,
  always back at whoever shot a member or the patrol, first as the patrol's `Engage` mode
  says. Guards hold fire on a siege's warships like everyone else; the siege counts them.
  A corporation's **enemy list** (#466, `Corp::enemies`, verb `enemy`) is read beside the summed
  standing by patrols and structures in "enemies" mode, as an OR, for factions (`f:<id>`) and
  corporations (`c<N>`); a declaration never makes a first strike lawful.
- **A ship flies a design, and a player's design is named by its content** (#279). A refit
  files `Ships::PlayerFit`'s design under `Ships::ContentId` and the ship flies that id; the
  snapshot carries only the id, so the host sends a `DesignDef` before the first snapshot
  that names one, the way a `LayoutDelta` goes first (#38). The fit rules and the price are
  `core/Fitting`, read by the server, the Fit tab and `preview_fit` alike -- never a copy.
  Refits happen only at a station whose archetype declares `shipyard`. A player's named
  library (`ClientSession::designLibrary`, name -> id) is a reference like a ship's: it is
  in the account save and the snapshot, gets its `DesignDef` first, and keeps the design in
  `designs.json` through pruning. Applying a saved design *is* `RefitShip` with its fit.
- **A structure's owner is not always an account** (#468). It may be a corporation,
  `corp:<id>` -- what a member builds is the corporation's -- or a faction, `faction:<id>`,
  and a `corp:` whose corporation is gone is abandoned. Ask the registry
  (`Corps::Registry::Commands`, `SameCorp`, `IdOf`, which all read `corp:<id>`) or
  `Simulation::StructureParty`, never `GetOwner() == account`: that silently denies every
  corporation its own structures.
- **Load `Archetypes` before building a world.** Entity constructors look themselves up
  in the registry, so an entity built before the load has no components and no glyph —
  it would silently be undockable and invisible rather than fail.
- **Comments referencing "M4f", "L2", "M0"** are historical milestone markers from the
  living-galaxy and netcode tracks. They describe *when* something was built, not what is
  planned.

## Planning

Milestones follow **releases** (owner, 2026-10-23): **Version 0.2 Beacon** is the next
release and playtest, **Version 0.3 Current** the one after (codenames run alphabetically:
Anchor, Beacon, Current, Drift, ...). An issue with no milestone is backlog. The thematic
milestones M0-M10 are closed; the tracks live on as epics: **#42** agents/MCP, **#43** the
data-driven world and its generated presentation, **#44** the player-mutable world (which
lists the former M8 builder issues). The
[milestones page](https://github.com/HEL3AN/econspace-mmo/milestones) is the live list and
ROADMAP.md says what is next. Check the milestone an issue belongs to before proposing sequencing. Ideas
proposed by an agent carry the `proposal` label and are not built until the owner says yes.
Owner decisions made while working are logged as comments on **#186**; a release or a tag
is the owner's call.
