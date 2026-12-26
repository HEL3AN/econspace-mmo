# EconSpace — Ship Designs (`data/ships.json`)

A ship is a **design**, and what it can do is read off its parts (#279, M8 groundwork). This
file holds the parts' function and the designs built from them; `Ships::Derive`
(`src/engine/core/ShipDesign.h`) turns a design into stats, cost and build time.

**Status (revised 2026-10-23): built.** Every step below is on main, fitting included (#334,
#378, #393, #397), and since #463 NPCs and players fight by one model: an NPC's hull and
volley are its design's (`combatHull`, `volley`), and cold fights and sieges are reckoned from
the same designs (`Ships::RoleFighter`). **Still planned:** NPC fits that come from the living
world rather than one doctrine design per role (#464); structure designs by players (M8).
The original status of step 5 follows.

**Status — step 5 of #279.** A design decides what its ship looks like (each section is
drawn, a frame lays them end to end and holds the hull to its class's silhouette) and what it
can do, for NPCs and players alike: a faction's **doctrine** names the designs each NPC role
flies, the **hangar** names the designs a station sells to players, and every ship's speed,
handling, hold, hull and guns are its design's. `ship.npc`, the one shape every role used to
share, is gone, and so is the hand-typed player catalogue: `GetShipCatalog()`
(`src/game/entities/ShipType.cpp`) is read off the hangar.

## The model

```
design = frame + { bow, mid × N, stern } sections + fit (modules on sockets, pinned counts)
```

- A **frame** is a hull class — Proposal A's interceptor, frigate, hauler, barge, raider,
  cruiser. It is the spine the sections hang on, says how many mid sections it takes, and
  holds every design on it to the class's **silhouette rule** (below).
- A **section** stands at one position — `bow`, `mid` or `stern` — exposes **sockets** (a
  kind and how many modules of it the section takes) and is **drawn** as a piece of hull.
- The **fit** puts modules on those sockets, each line with a whole **count**. A count that
  carries function is pinned in the design, never drawn from the seed.

### Why function lives here and not on the module library

`data/modules*.json` is the *look*: a module in several **variants**, and which variant an
object wears is its seed's choice (#139); a kit line's count may be the seed's too. Neither
may change what a ship can do — two Haulers of one design carry the same hold whichever
hatches they wear. So function is written **once per module, never per variant**, in this
file, keyed by the module's id. The render library and this file name the same modules (a
test checks every id and socket against it), and stats are computable on a server that
draws nothing.

## Format

```json
{
    "rules": { "speedBase": 30, "speedPerAccel": 1.2, "rcsPerTurn": 183,
               "buildSecondsPerMass": 4, "buildSecondsPerPart": 6, "plain": 0.5 },
    "modules": [
        { "id": "hull.engine", "mass": 5, "provides": { "thrust": 8400 }, "cost": { "Iron": 10, "Crystal": 4 },
          "look": { "stern": { "mount": "out", "turn": 180, "scale": 0.14, "z": -1 } } }
    ],
    "sections": [
        { "id": "stern.twin", "position": "stern", "mass": 4, "cost": { "Iron": 16 },
          "sockets": { "stern": 2, "side": 2, "edge": 2 },
          "shape": { "sections": [
              {"form": "bar", "length": 0.3, "width": 0.34, "role": "hull", "pitch": 0.12},
              {"form": "bar", "at": [-0.03, 0.2], "length": 0.36, "width": 0.15, "role": "hull", "mirror": true} ] } }
    ],
    "frames": [
        { "id": "interceptor", "class": "interceptor", "mass": 8, "mids": [1, 1], "minAspect": 1.6,
          "provides": { "mining": 2 }, "cost": { "Iron": 30 } }
    ],
    "designs": [
        {
            "id": "courier", "name": "Courier", "frame": "interceptor",
            "bow": "bow.needle", "mid": ["mid.slim"], "stern": "stern.twin",
            "fit": [ { "module": "hull.engine", "in": "stern", "on": "stern", "count": 2, "scale": 0.14 } ]
        }
    ]
}
```

| Field | Where | Description |
|------|------|----------|
| `mass` | module, section, frame | required, more than 0 |
| `provides` | module, section, frame | optional; `thrust`, `rcs`, `cargo`, `ore`, `mining`, `hull`, `damage` — each summed over the ship |
| `cost` | module, section, frame | required; resource → positive whole amount, as a blueprint's (#39) |
| `position` | section | `bow`, `mid` or `stern` |
| `sockets` | section | socket kind → capacity; kinds: `top`, `edge`, `bow`, `stern`, `front`, `side`, `spine`, `bottom` — the kit's own words. A ship's end is a `bow` at the bow and a `stern` at the stern and nowhere else, so there is one stern |
| `shape` | section | required; what it is drawn as, +x forward — see "Drawing a design" |
| `look` | module | optional; socket kind → how it meets that socket when drawn: `mount`, `turn`, `scale`, `z`, as on a kit line |
| `class` | frame | the hull class it is (Proposal A) |
| `mids` | frame | `[least, most]` mid sections |
| `minAspect` | frame | required; the hull is at least this long for its width |
| `bowHeavy` | frame | optional, default false; the class may carry its mass forward of the middle |
| `plain` | rules | the share of a drawn ship's sockets its trim leaves empty |
| `cruise` | rules | the share of its top speed an NPC flies its rounds at |
| `baseHull` | rules | the structure every ship has in a fight beyond what its parts give, whoever flies it |
| `baseGun` | rules | the shot every ship fires with no guns fitted; fitted guns add to it |
| `gun` | rules | the base gun's aim (#619): `optimal`, `falloff`, `tracking` (rad/s), `signatureRes`, all above zero |
| `gun` | module | optional, on a module that provides `damage`: its aim, the same four numbers; without it the rules' base gun's |
| `locks`, `lockRange` | provides | what a frame or module adds to the lock slots and the lock range (#619) |
| `lockRange`, `lockBase`, `lockRef`, `lockMin`, `lockMax`, `lockGrace`, `scanRes` | rules | how a lock forms and is lost (#619, `core/Lock.h`): the reach of every hull's sensors, the seconds a target of signature `lockRef` takes at `scanRes` 1, the clamp, and the grace a held lock lasts out of reach |
| `hangar` | top level | what a station sells to players, in order: `{ "design", "price" }`, the starter first — see "The hangar" |
| `fit[].scale` | design | optional; how big the module is drawn, over its `look` |
| `frame`, `bow`, `mid`, `stern` | design | the frame and one section per position; `mid` is a list |
| `fit[].module` | design | a `modules` id |
| `fit[].in` / `on` | design | the position whose sections carry it, and the socket kind |
| `fit[].count` | design | a whole number ≥ 1 — never a range |

`provides` takes only what a stat is derived from. `hull` and `damage` arrived with the NPCs
that read them (step 4); shields and sensors arrive with the stat that reads them -- accepted
before that, they would be numbers nothing uses.

## Derivation

All sums run over the frame, every section and every fitted module × its count.

| Stat | Rule | Game field (`ShipStats`) |
|------|------|----------|
| mass | Σ mass | — |
| acceleration | Σ thrust / mass | `thrustPower` |
| top speed | `speedBase + speedPerAccel × acceleration` | `maxSpeed` |
| stabiliser | Σ rcs / mass | `rcsAccel` |
| turn rate | stabiliser / `rcsPerTurn` (rad/s) | `turnSpeed` |
| hold | Σ cargo + Σ ore | `cargoCapacity`; the ore part, room only mined goods may fill, is `oreCapacity` (#572) |
| mining | Σ mining | `miningRate` |
| parts' structure | Σ hull | `hull` |
| fitted guns | Σ damage | `damage` (an armed role's design must have some) |
| cruise | top speed × `cruise` | `NpcShip` speed |
| structure in a fight | Σ hull + `baseHull` | `combatHull`: `NpcShip` and `ShipStats` hull |
| volley | Σ damage + `baseGun` — what one volley takes off a target | `volley`: `NpcShip` and `ShipStats` damage |
| cost | Σ cost per resource | — |
| build time | `buildSecondsPerMass × mass + buildSecondsPerPart × parts` | — |

The constants are in `rules` so they are tuned with the parts. The hangar price in credits
is the hangar's (below); what a station charges for a design is the market's question, not
the part list's.

## Load errors

As everywhere in content (#191), a mistake is an error that names it, never a default:
an unknown field anywhere (including inside `provides`, `rules` and a fit line), a missing
or non-positive mass, a missing or empty cost, a resource that does not exist, a socket
kind that does not exist, a part defined twice, and every design that does not validate.

A design **validates** when every name exists, each section stands at the position it is
put in, the frame's mid count holds, and:

- **every module is placed** — the lines sharing a position and a socket kind fit in the
  capacity of that kind summed over the sections at that position. A fit that runs out of
  sockets is an invalid design, never a quietly weaker ship;
- **drives sit in the stern** — a module that provides `thrust` is only fitted `in: stern`,
  so the engine mass is always astern (bow ≠ stern);
- **what is mirrored comes in pairs** — a count on a `side` or `edge` socket is even, since
  ships are bilateral;
- **the hull keeps its class's silhouette** — laid out, it is at least `minAspect` times as
  long as it is wide (no capsule or oval as a main body; 1.6 or more for every class but the
  barge), and the middle of its area is aft of the middle of its length — the drives are the
  heaviest thing on a ship — unless the frame is `bowHeavy`, which only the barge is.

And a section's drawing is held to what a ship is: its hull parts are on the axis and square
to it, or `mirror`ed (bilateral); never `repeat`ed (a repeat turns about the centre and puts
the second wing in front of the nose); and fixed — no module, range, palette or chance — so
the class rule holds for every ship of a design. What the seed varies is the trim on the hull.

## Drawing a design

A section's `shape` is `{ "sections": [...], "kit": [...], "parts": [...] }` in the grammar of
`world_format.md`, in the section's own frame with +x forward: `sections` its hull, `kit` the
trim that goes on it (a kit line's `in` counts this section's own hull parts; absent, any of
them), `parts` anything else — lights, panel lines. `Ships::ShapeOf` turns a design into the
shape an archetype carries:

1. the sections are laid end to end along x, stern to bow, each by how far its hull reaches,
   and the whole is centred on the middle of its length;
2. every fit line becomes a kit line that carries function (`"fit": true`) with the design's
   count, on the hull parts of every section at its position (`"in": [..]`), looking as the
   module's `look` for that socket kind says, at the line's own `scale` if it gives one;
3. the sections' trim follows, after the function, and the kit is bilateral.

So the count on the hull is the count in the design, and a test holds every drawn design to
placing every fit line in full at every seed. A wing is a **handed** module: one of a pair,
placed as the +y one as drawn and the other as its reflection (`world_format.md`).

An archetype draws a design by naming it — `"design": "courier"` instead of a `shape`.

## The hangar: what players fly

```json
"hangar": [
    { "design": "scout", "price": 0 },
    { "design": "courier", "price": 2500 },
    { "design": "hauler", "price": 3000 },
    { "design": "miner", "price": 4200 }
]
```

The hulls a station sells to players, each a design and its list price in credits (what a
station charges is that times the buyer's standing, `ShipPriceMultiplier`). The first is the
**starter**, which every pilot owns. An account owns hulls **by their place in this list**,
so the order is the id: a hull is added at the end and never moved or taken out, or every
save that owns one would own another.

`GetShipCatalog()` is read off it: a hull's name is its design's, and its speed, handling,
hold, mining, hull and gun are `Ships::Derive`'s. The server flies a player's ship by those
numbers, the client predicts its own with the same ones (`Sim::StepPlayerShip`), and the
hangar window and the agent's `hangar` tool show them -- one source, so a number a pilot is
shown is the number the ship flies by.

A ship under a player is the same design an NPC would fly, and fights the same (one combat
model, owner 2026-10-22, #186): `baseHull` more structure than its parts give and a gun of
`baseGun` a shot that a fitted gun adds its damage to, a volley every
`Ships::PLAYER_FIRE_INTERVAL` from `Sim::PLAYER_WEAPON_RANGE`, whoever flies it. Only the
shields are a player ship's alone, as before. The two rules are what every player hull had
before hulls were designs -- 100 hull and 16 a shot -- less what the frames already give, so a
hauler is a little tougher than a courier because its frame is. What makes a raider weaker or
stronger than a pilot is its fit, here, and never a multiplier in code; a cold system's fights
and a siege's attrition are reckoned from the same numbers (`Ships::RoleFighter`).

`ship.player` names the starter's design instead of a shape of its own: it says what a
player's ship *is* (its glyph, layer and size), and the design it flies says what it looks
like -- the shape of the `Npc` archetype that draws that design. The snapshot carries the
design of every other player's ship, so a Hauler is a hauler to everyone. A hangar design no
`Npc` archetype draws is a load error, as a doctrine's is.

Load errors: no hangar or an empty one, an entry that is not a design, a design in it twice,
a missing or negative price, and any other field.

**Before and after.** The hand-typed numbers against the derived ones (price unchanged):

| Hull | Thrust | Turn | Top speed | Stabiliser | Hold | Mining | Hull | Shot |
|------|------|------|------|------|------|------|------|------|
| Scout, before | 340 | 3.2 | 440 | 600 | 50 | 3 | 100 | 16 |
| Scout, after | 340 | 3.28 | 438 | 600 | 50 | 3 | 96 | 16 |
| Courier, before | 480 | 4.2 | 620 | 820 | 35 | 2 | 100 | 16 |
| Courier, after | 480 | 4.50 | 606 | 823 | 35 | 2 | 92 | 16 |
| Hauler, before | 220 | 2.2 | 300 | 380 | 200 | 2 | 100 | 16 |
| Hauler, after | 227 | 2.13 | 302 | 389 | 200 | 2 | 108 | 16 |
| Miner, before | 260 | 2.6 | 360 | 460 | 120 | 7 | 100 | 16 |
| Miner, after | 263 | 2.46 | 345 | 450 | 120 | 7 | 108 | 16 |

The worst is the Courier's turn, +7%; a test holds every number within 10%. The interceptor
frame's structure went from 40 to 44 for it -- no NPC flies one.

## Doctrines: what NPCs fly

```json
"doctrines": {
    "default":   { "trader": ["hauler"], "miner": ["miner"], "patrol": ["cutter"],
                   "pirate": ["raider", "prowler"], "warship": ["cruiser"], "guard": ["cutter"] },
    "Syndicate": { "patrol": ["cruiser", "cutter"] }
}
```

A doctrine maps each NPC role (`trader`, `miner`, `patrol`, `pirate`, `warship`, `guard`)
to the designs it flies. The server looks up a role under the faction's id from
`factions.json` first, then under `default` for any role the faction leaves out.
It picks a design when it creates a ship. The ship keeps that design for life.
A system warming from its aggregate (#295) picks **by the ship's place in its role** -- the
n-th patrol flies the n-th pick -- so the same system looks the same every time it warms,
whatever warmed before it; a ship sent in later picks by its id. The pick travels in the
snapshot (`design`, `PROTO_VERSION` 18), so the client draws the ship the server simulates
instead of guessing it from the role.

An NPC cruises at the design's top speed times `rules.cruise`. Its combat hull and volley
include `baseHull` and `baseGun` just as a pilot's do. The client draws the archetype
that names the design, at that archetype's size. For an unknown design the client
falls back to the doctrine's first pick for the role.

The loader rejects unknown factions, roles and designs, a default that leaves a role
out, combat designs that cannot fire and designs with no `Npc` archetype. Patrols,
guards and warships need fitted guns. Pirates can fly a frame with just its base gun
if the same doctrine also fields that frame with fitted guns (#677).

**The first fight (#677).** One gate from a start, in the security band from
`pirateSeedBelow` (inclusive) to `pirateLurkBelow` (exclusive), a gang that does not
hold the system flies its doctrine's lowest sustained DPS design. The band uses base
security so the arrival of police cannot upgrade the gang. The director and the cold
pass use the same choice, including before the first fleet pass. The Prowler is the
Raider without the railgun. A Scout can close to 100–200 units and win with its base gun.

**Before and after.** Every NPC used to have a hull of 60, a volley of 6 (7 against a
player) and a speed rolled between 120 and 180. A test holds the original designs' parts
within 15% of that.

| Role | Design (class) | Speed | Hull | Volley |
|------|------|------|------|------|
| before, every role | `ship.npc` | 120-180, mean 150 | 60 | 6 |
| trader | hauler (hauler) | 142 | 108 | -- |
| miner | miner (barge) | 162 | 108 | -- |
| patrol | cutter (frigate) | 161 | 108 | 22 |
| patrol, Syndicate | cruiser (cruiser) / cutter | 151 / 161 | 114 / 108 | 22 |
| pirate | raider (raider) | 158 | 108 | 22 |
| pirate | prowler (raider) | 173 | 108 | 16 |
| warship | cruiser (cruiser) | 151 | 114 | 22 |

Hull and volley are the design's in a fight (`combatHull`, `volley`), the same as a player's
ship of it. Until #186 an NPC had only its parts' hull and guns (60 and 6 a volley) and fired
every 0.9 s from 230 -- about 7 a second against 44 from the same design under a player; it
now fires at the player's cooldown, so at optimal range the Raider deals 44 a second
and the Prowler 32.

## Families, lines and variants (#464)

```json
"families": {
    "laser":   { "name": "lasers",   "modules": ["weapons.laser"],   "goods": ["Crystal", "Circuits"] },
    "railgun": { "name": "railguns", "modules": ["weapons.railgun"], "goods": ["Steel", "Ammunition"] }
},
"lines": {
    "heavy": { "name": "heavy", "bow": ["bow.wedge", "bow.blunt"], "mid": ["mid.belt"],
               "stern": ["stern.row"], "goods": ["Steel", "Iron"] }
}
```

A **family** is a kind of gun: its weapon modules, and the goods it is made of. A **line** is a
way of building a hull: at each position, the sections it prefers, best first, and its goods.
The goods are what a region's style weighs the family or line by
([npc_fits_living_world.md](npc_fits_living_world.md)); both lists are optional.

Every stock design that carries a family's gun comes in **variants**, made when the catalogue
loads, on every side of the wire: each family on its own hull and on each line. A variant puts
the family's first module wherever the design had any family's gun, as many as before, at the
module's own drawing size; and takes, position by position, the first of the line's sections
the design still validates with, else its own -- every mid alike. Its id is
`<design>~<family>` or `<design>~<family>~<line>` (`cutter~railgun`, `raider~laser~light`), its
name the design's with the family's and the line's ("Cutter (railguns, heavy)"); the variant of
a design's own family on its own hull is the design itself. `FindDesign` finds a variant like
a stock design, and it is drawn as its stock design's archetype wearing its own shape, so an
NPC flying one needs no `design` message.

A pirate with only the base gun takes the region's hull line alone, for example
`prowler~~heavy`. The empty family keeps the base gun and its aim. Each line gets its
share once, and captured guns go to the designs that can fit them.

Load errors: a family module that is not a gun or is in two families, a good that is not one,
a line section that does not stand at the position it is listed under, an id with `~`, any
other field, and a variant that does not validate.

## Damage types and layers (#464, slice 8)

```json
"damageTypes": ["energy", "kinetic"],
"layers": { "shield": { "energy": 1.25, "kinetic": 0.75 },
            "armour": { "energy": 0.75, "kinetic": 1.25 },
            "hull":   { "energy": 1,    "kinetic": 1 } },
"families": { "laser": { "...": "...", "damage": { "energy": 1 } } },
"lines":    { "heavy": { "...": "...", "resist": { "armour": { "kinetic": 0.9 } } } },
"rules":    { "minEffect": 0.6 }
```

Every weapon damages every layer, only better or worse (owner, 2026-10-23): no gun is useless
against anything. A ship has three layers hit in order -- **shield** (a player's ship only),
**armour** (what a part's `provides.armour` gives; `hull.armour` gives it instead of hull, so
`combatHull` is the same whole) and **hull**. A family's `damage` is shares over the types and
sums to 1; a volley is its guns' shares of the design's volley, and the base gun's remainder
is untyped, 1.0 against everything. A layer takes a type at its `layers` multiplier times the
shift of the target's hull line (`resist`, a variant's own line; a design with none shifts
nothing). A hit takes a layer's pool at `amount x multiplier`; a layer that breaks carries
what it did not hold, raw, to the next. The cold pass reads the same arithmetic
(`Ships::Bite`: 1 over the seconds to strip armour, then hull). `minEffect` is the least any
family does to any layer of any line, and an entry that could fall below it is a load error.
Without `damageTypes` every multiplier is 1.

## How it maps to the hull classes (Proposal A)

| Ship | Frame (class, min. aspect) | Bow | Mid | Stern | What makes it its class |
|------|------|------|------|------|------|
| Scout | frigate, 2.0 | `bow.blunt` | `mid.spine` | `stern.single` | a pointed nose, a straight spine, a wider drive block with a thruster each side; one pod; a tractor |
| Courier | interceptor, 1.6 | `bow.needle` | `mid.slim` | `stern.twin` | a dart: a long needle widening aft, swept wings on the rear third, two drives on nacelles |
| Hauler | hauler, 3.0 | `bow.cab` | `mid.keel` × 2 | `stern.cluster` | a small cab ahead of a long thin keel with four pods along it; no wings |
| Miner | barge, 1.2, bow-heavy | `bow.hammerhead` | `mid.hopper` | `stern.twin` | the one bow-heavy class: a hammerhead with two arms reaching forward, a tractor at each tip; a hopper amidships |
| Cutter | frigate, 2.0 | `bow.blunt` | `mid.spine` × 2 | `stern.single` | the scout's frigate stretched by a second spine, a gun on each, armour plates on the bow |
| Raider | raider, 1.6 | `bow.fang` | `mid.slim` | `stern.single` | a split bow -- two prongs either side of a short nose with a railgun between them -- swept wings, armour plates on the bow, one drive with a thruster each side |
| Cruiser | cruiser, 2.0 | `bow.wedge` | `mid.belt` | `stern.row` | a broad wedge widest aft, a railgun on the bow, the bridge amidships, an armour belt along a wide mid, three nozzles on a split stern |

Every frame provides `mining: 2` — the cutting beam every hull carries today — and the
barge's bow and tractors add to it. A frame provides the structure of its class (`hull`), and
armour plates add to it. The raider's asymmetry budget from Proposal A (one bolted-on part on
one side) is not in the grammar yet: a kit is bilateral, and a raider reads as a raider by its
split bow.

## Next steps

1. **Grammar** -- done (#316). A kit line can go on a `bow`, `stern`, `front`, `side`, `spine` or
   `bottom`, which name places a long section already has (`world_format.md`, "A ship's
   socket kinds"), and a line that carries function says `"fit": true`: one whole count, a
   module rather than a tag, placed before the trim and past `plain`. A test holds every ship
   archetype to wearing what `provides` something only on such lines.
2. **Frames per class** -- done. A section here has the shape it is drawn with, a design
   resolves to the shape JSON the renderer reads (`Ships::ShapeOf`), and the frame enforces
   its silhouette rule as a load error. A section's sockets say `bow`/`stern` where they said
   `end`, the grammar's words. The gallery card shows the stats.
3. **NPC roles → designs** -- done. A faction doctrine picks a design per `NpcRole`, an
   NPC's speed, hull and guns are its design's, the snapshot carries the design, and
   `ship.npc` is retired (not kept as a fallback: an unknown design falls back to the
   doctrine's pick). Raider and cruiser frames, with their sections.
4. **Player ships are designs** -- done (step 5). The hangar lists designs, `GetShipCatalog()`
   is derived from it, `ship.player` is drawn as the design it flies, and the client predicts
   its own ship with the same numbers the server flies it by.
5. **Fitting** -- done (#334, #378, #393, #397): a ship flies a design filed under its
   content (`Ships::ContentId`), refits happen at a `shipyard` station and are paid in
   credits, and a player keeps a named library of designs. As planned:
   a player changes the fit of a hull they own. The seam is `ShipStats`
   -- everything the game reads about a player's ship comes through it, from `Derive` -- so a
   refit is a design per ship rather than per hangar entry, and a fitted gun adds to
   `baseGun` the way it adds to an NPC's volley. A per-ship design has to travel with the
   account (a save version) and in the snapshot (`design` is an id today).
