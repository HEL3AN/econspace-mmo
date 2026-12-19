#pragma once

#include "core/ShipDesign.h"
#include "entities/EntityKind.h"
#include "render/Silhouette.h"
#include "raylib.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

// What a kind of object IS, stated as data rather than implied by a C++ class (#34).
//
// The class hierarchy answers "what can this do?" by identity: a thing is dockable
// because it is a `Station`. That has two costs the project can no longer pay. A player
// cannot build a new kind of object (#44), because a new kind means a new class and a
// recompile. And an agent (#42) cannot reason about an object it has never been told
// about, because the capability lives in the type system rather than in anything it can
// read.
//
// An archetype turns both around. It names a kind of object, says how it looks, and
// lists the components it has. Simulation passes ask for components — "everything
// dockable within range" — so a newly invented object joins those passes by declaring a
// component, not by editing them.
//
// This is deliberately NOT a general entity-component system. Entities keep their
// classes for now; the archetype is the vocabulary the two directions above need, and
// the hierarchy is migrated onto it pass by pass.

// What an object can do. Each value is a capability some simulation pass looks for.
enum class Component
{
    Dockable,     // a ship can dock with it
    Mineable,     // holds a deposit that can be extracted
    Market,       // buys and sells resources
    Defensive,    // fires on hostiles within range
    Storage,      // holds cargo that is not aboard a ship (#438)
    JumpLink,     // connects this system to another
    Hazard,       // changes the conditions of anything inside it
    Salvageable,  // pays out once to whoever reaches it first
    Buildable,    // a player can construct one; a blueprint says how (#39)
    Shipyard,     // a docked ship can be refitted here (#279 fitting)
    Signature     // hidden from a pilot until their scan resolves it (#346)
};

// The JSON key this component is written under, and the name it is reported by.
const char* ComponentName(Component c);

// All components, in declaration order — for iterating without hard-coding the list.
const std::vector<Component>& AllComponents();

// A set of components as a bitmask. Small enough to copy, cheap enough to ask in a
// per-tick loop, which is the whole reason the passes are allowed to query it.
class ComponentSet
{
public:
    bool Has(Component c) const { return (bits_ & Bit(c)) != 0u; }
    void Add(Component c) { bits_ |= Bit(c); }
    bool Empty() const { return bits_ == 0u; }

    unsigned int Bits() const { return bits_; }

private:
    static unsigned int Bit(Component c) { return 1u << static_cast<unsigned int>(c); }

    unsigned int bits_ = 0u;
};

// How an object looks, kept separate from who draws it (#35). A glyph backend, a text
// backend and the existing shape/sprite path all read the same three fields; none of
// them needs the object's C++ type.
// How a glyph occupies space. This is the grammar of the ASCII look (#36), and it is
// three values rather than one because a nebula three thousand units across is not the
// same kind of thing as a ship sixteen units across, and drawing both as one character
// scaled to fit makes the larger one unreadable.
enum class GlyphStyle
{
    Point,       // one character, sized from the object — a star, a planet, a station
    Region,      // an area: the character scattered around its extent — a nebula, a belt
    Directional  // a character turned to face the way the object is heading — a ship
};

struct Visual
{
    std::string glyph = "?";  // one character in the ASCII presentation
    std::string sprite;       // texture name for the sprite backend; empty means shapes only
    Color       color = { 255, 255, 255, 255 };
    int         layer = 0;  // draw order, lowest first
    GlyphStyle  style = GlyphStyle::Point;

    // What this object lights, if anything (#119). A star is the obvious case and a
    // beacon a player builds is the point: saying it here rather than testing for
    // EntityKind::Star means a new kind of light needs no renderer change, which is the
    // same bargain the rest of the archetype makes. Zero radius means it emits nothing.
    float lightRadius = 0.0f;     // world units at which its light has fallen to nothing
    float lightIntensity = 0.0f;  // brightness at the source
    // Whether its light lights the object itself. False by default: a light at an object's
    // own centre reaches every part of its hull at full strength from inside and flattens
    // it, so a beacon is lit by the system's other lights like any hull. True keeps the
    // object out of shading altogether, which is what a star is -- a light, not a surface.
    bool lightSelf = false;

    // What it is made of (#122): a composition of parts, not one figure. Empty means the
    // backend falls back to the shape it used to compile in for this EntityKind.
    Render::Shape shape;

    // Which material shades it (#121), by id from data/materials.json. Empty means the
    // object is drawn plain, which is what everything did before materials existed and
    // what everything still does on a machine whose driver refused the shader.
    std::string material;
    // Whose style a built thing is in (#516): a livery id from data/materials.json, for what
    // no faction owns -- a wreck, a gate. Whoever does own a thing paints it in their own
    // culture instead; empty means the default livery.
    std::string livery;
};

// One entry of the registry.
struct Archetype
{
    std::string id;    // "station.trade_hub" — how world data refers to this
    std::string name;  // "Trade Hub" — what a player is shown
    EntityKind  kind = EntityKind::Unknown;

    Visual visual;
    float  defaultSize = 0.0f;  // used when the instance does not give its own

    // The ship design it is drawn from (#279), by id in data/ships.json; empty for anything
    // that is not one. Its shape is then the design's, made when the archetype is loaded,
    // and an archetype that names a design writes no shape of its own.
    std::string design;
    // A field with a life (#617): which stretch of it this look is for -- "arriving", "fresh",
    // "mature" or "scattered". events.json names an archetype for each, and the field is
    // given the next one at each boundary; a client reads the same word to say where the field
    // is in its life. Empty for anything else.
    std::string phase;
    // What a pilot calls that stretch where "fresh" does not say it ("tail streaming" for a
    // comet): the overview, the target card, the scan and the agent's `observe` say this word
    // for the phase when there is one (#617 slice 4).
    std::string stage;
    // Which way a field's composition lies (#617 slice 4): "planet" -- across the line from the
    // nearest planet, as an impact's arc runs along its orbit (the default) -- or "star", with
    // its +x towards the nearest star, so a comet's tail (-x) points away from the light. Both
    // ends know where the bodies are, and nothing about it is sent.
    std::string facing;
    // What that design can do, derived once when the archetype is loaded (#279 step 4): an
    // NPC flying it takes its speed, hull and guns from here.
    Ships::Stats ship;

    // Where this archetype lives in a system file, and what it is called there.
    // `worldCategory` is the JSON array ("stations", "gates", …); `worldSubType` is the
    // value of that category's type key ("Military", "Ice"). An empty category means the
    // archetype is not something an editor or a player places — a star is one per system,
    // a ship is not scenery.
    //
    // This is a bridge, and it disappears when system files name archetypes by id
    // directly (#34). Until then it is what lets the editor palette come from the
    // registry rather than from a hard-coded list.
    std::string worldCategory;
    std::string worldSubType;

    bool Placeable() const { return !worldCategory.empty(); }

    ComponentSet components;

    // Component parameters, flat and typed. A property bag of string→double would have
    // been shorter to write and would have moved the guessing rather than removed it:
    // the point of putting object types in data is that what a thing can do stops being
    // something the reader has to infer.
    float       dockRange = 0.0f;          // Dockable: added to the object's radius
    float       extractRate = 1.0f;        // Mineable: times the ship's mining rate (#193)
    float       extractRange = 0.0f;       // Mineable: added to the object's radius
    float       salvageRange = 0.0f;       // Salvageable: added to the object's radius
    float       jumpRange = 0.0f;          // JumpLink: added to the object's radius
    float       weaponRange = 0.0f;        // Defensive
    float       weaponDamage = 0.0f;       // Defensive: per second
    std::string weaponType;                // Defensive: its damage type (#557); empty -- untyped
    float       storageCapacity = 0.0f;    // Storage: units a player structure keeps (#438)
    float       hazardRadius = 0.0f;       // Hazard: 0 means "the object's own radius"
    bool        hazardHidesShips = false;  // Hazard: ships inside are invisible to NPCs
    float       refitMarkup = 1.5f;        // Shipyard: what a module costs over its ore here
    float       signatureStrength = 0.5f;  // Signature: what one scan pass resolves of it, 0..1

    bool Has(Component c) const { return components.Has(c); }
};

// The registry the free functions below read is the *current* one (#356). A process that
// never makes another has one, loaded once, as before. A world that must not share one -- a
// test with two hangars, the editor previewing a pack -- owns a `Registry` of its own, loads it
// under a `Scope` and reads it under one. The current pointer is not thread-local: a thread
// other than the one that holds the scope must not read the registries (the background save
// writer, #592, only writes prebuilt JSON and must stay so).
namespace Archetypes
{
// Designs players made, and the archetype each is drawn as (#279 fitting). Held by pointer so
// that adding one never moves another: a ship keeps its look by pointer.
struct AddedDesign
{
    Ships::Design design;
    Archetype     look;
};

struct Registry
{
    std::vector<Archetype>                              archetypes;
    std::string                                         error;
    Ships::Catalogue                                    ships;
    unsigned                                            generation = 0;
    std::map<std::string, std::unique_ptr<AddedDesign>> added;
};

// The registry the functions below read and Load writes.
Registry& Current();

// Makes a registry the current one for a scope, and puts the previous one back after.
class Scope
{
public:
    explicit Scope(Registry& r);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Registry* previous_;
};

// Reads data/archetypes.json. Returns false and leaves the previous contents in place
// if the file is missing or malformed; Error() then says what went wrong. Callers that
// cannot run without a world should treat that as fatal rather than limping on with an
// empty registry.
bool Load(const std::string& path);

// Null when no archetype has that id. Callers are expected to check: an unknown id in
// world data is a content error, and silently substituting a default would hide it.
const Archetype* Find(const std::string& id);

// The same lookup, writable. Everything except the world editor reads the registry, and
// this is the one caller that edits it: a look is tuned by moving a number and watching
// the picture change (#118), and entities borrow their archetype by pointer, so an edit
// here shows up everywhere at once without rebuilding anything. It does not touch the
// file -- see ArchetypeEdit for that.
Archetype* Mutable(const std::string& id);

// The ship catalogue read from beside the archetypes (data/ships.json), which the archetypes
// that name a design are drawn from. Empty when there is no such file.
const Ships::Catalogue& ShipCatalogue();

// The Npc archetype that draws a ship design (#279 step 4): what an NPC flying it looks like,
// and the shape a player's ship of that design borrows (step 5). Every design a doctrine names
// or the hangar sells has one -- Load refuses either whose ship nobody draws. Null for a
// design no Npc archetype names.
const Archetype* ForDesign(const std::string& design);

// A design a player made (#279 fitting), made known to this process: the server when it
// files one, a client when it is told about one (Proto::DesignDef). It is validated against
// the catalogue, and from then on FindDesign has it and ForDesign draws it -- as the stock
// archetype of its frame, wearing this design's shape. Adding one that is already known is
// nothing. False, with the reason, for a design that does not validate or cannot be drawn.
// What is added stays until the next Load, and an added archetype never moves: a ship holds
// it by pointer, as it holds a stock one.
bool AddDesign(const Ships::Design& d, std::string& error);

// A design by id: a stock one from ships.json, or one added above. Null for neither.
const Ships::Design* FindDesign(const std::string& id);

// Counts the loads, so something built from the registry -- the hangar catalog -- can tell
// that what it was built from has been replaced.
unsigned Generation();

// Every archetype declaring the given component.
std::vector<const Archetype*> With(Component c);

// Every archetype of the given kind, in file order.
std::vector<const Archetype*> OfKind(EntityKind kind);

const std::vector<Archetype>& All();

// Why the last Load() failed. Empty after a successful load.
const std::string& Error();
}  // namespace Archetypes
