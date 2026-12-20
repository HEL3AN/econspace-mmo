# EconSpace 0.2 "Beacon" — devlog draft

> Draft of the itch.io devlog post and the GitHub release notes for 0.2. Pictures are named
> from `media/`; the full list of changes is in [CHANGELOG.md](../../CHANGELOG.md).

---

## EconSpace 0.2 "Beacon": a fight you can read, a world that makes its own fields

0.1 "Anchor" was a world and a server that kept it. 0.2 "Beacon" is the first version where
the things you do in that world have weight: a fight has rules you can learn, a mining field
has a story, and a deal between two pilots has a risk each of them can see.

**This release starts a new world.** The protocol, the save and the generator all changed
since 0.1, so a 0.1 client cannot join, and old worlds do not load.

### Combat you can read

In 0.1 a gun simply fired at whatever you had selected. 0.2 replaces that with combat in the
spirit of EVE, built as one system for players and NPCs alike:

- **Lock, then fire.** Selecting a ship is free and commits to nothing. A lock takes time —
  the target's size against your sensors, about two seconds from one frigate to another — and
  holds one of your ship's lock slots. The pilot you lock is told.
- **Range and tracking.** Every gun has an optimal range, a falloff and a tracking speed. A
  laser hits hard up close and follows a target well; a railgun reaches far and turns slowly.
  A small ship circling close is hard to hit, and the overview shows each ship's angular
  speed so you can see it. There are no dice: the server works every hit out from where both
  ships really are.
- **Modules, energy and ammunition.** Weapons sit in slots on a module bar, grouped as you
  like. Lasers draw from a capacitor; railguns fire ammunition from your hold. Shields start
  to refill a few seconds after the last hit. The Fit tab shows what a fit does in a long
  fight, not only in the first volley.
- **A safety level.** Attacking a lawful ship in policed space is a crime, and the police
  answer. By default the game now refuses a criminal lock and names the law you would break;
  you can set it to ask first, or to stay out of your way.

And so that a first fight is close to home, a lone pirate now lurks one jump out of every
starting system — part of the world's own numbers, shown on the map. Be warned: it carries a
railgun and opens fire from far away. The free starter ship alone loses to it; fit a laser at
the start's shipyard and close in, and you win. A gentler first pirate is the first thing on
the list after this release.

![Combat: a locked pirate, the module bar and the capacitor](../combat-lock-and-capacitor.jpg)

### A world that makes its own fields

In 0.2 the world makes its own ore:

- **Impacts and collisions.** A stream of rock strikes a planet and leaves debris spreading
  along its orbit; two rocks of a belt collide and shed rich fragments. Every region rolls
  for them over time, from its seed and the clock, and pays for them from its own ore bank.
- **Comets.** A comet falls through a system over several hours, its tail always turned from
  the star, and can be mined as it passes — if you follow it. Vents wake on ice worlds and
  puff ice for a few days.
- **You see it coming.** A large event is announced before it arrives, with a countdown in
  the overview; then the field changes its look through its life — fresh, mature,
  scattered. The news reports it in chat, and a pilot who logs in later hears the day's news.

![A comet crossing a system, and the news about it](../comet-tail-and-news.jpg)

### Trade between pilots

Pilots can now trade ships and structures, not only goods, and post **courier contracts**:
goods to be carried to another station, with a reward, and a collateral the courier puts up.
Deliver in time and you are paid and get the collateral back; lose the cargo and the poster
keeps it. The board shows how much of the goods' value the collateral covers and what the
NPC freight service would charge for the same trip.

![Posting a courier contract](../courier-contract.jpg)

### The first ten minutes

A playtest from a newcomer's point of view showed where the start lost people, and it was rebuilt around that:

- The start screen says what each start is like: security, how far the pirates are, the
  temperament of the faction you would live under.
- The first screen opens only what you need, and a **NEXT** line tells you what to do.
- Mining jobs pay what the ore is worth at that station, plus a premium.
- The HUD's lines and plates never sit on top of your windows any more.
- The galaxy map labels every star without the text running together.

![The galaxy map at a start](../galaxy-map-pirates.jpg)

### For agents

`econagent`, the MCP server that lets a language model play, gained everything above:
`lock`, `unlock`, `module` and the safety level; courier contracts; the capacitor, ammunition
and hit estimates in `observe`; and the NEXT line, so an agent starts the same way a person
does. The reference is in [docs/agents/](../../docs/agents/).

### Hosting

Nothing changes in how a server is run: one command, an allowlist, a console. The guide is
[docs/hosting.md](../../docs/hosting.md). A client still plays only on a server of the same
release, and says which one to get if they differ.

### What is next

0.3 "Current" brings trading charts between pilots, the rest of combat (repair and
afterburner modules, the length of a duel) and more of the world's own events. Feedback from
this playtest decides the order. Bugs go to
[Issues](https://github.com/HEL3AN/econspace-mmo/issues), ideas and impressions to
[Discussions](https://github.com/HEL3AN/econspace-mmo/discussions).

EconSpace is open source (MIT), written in C++17 on raylib, and built with AI agents as part of the team.
