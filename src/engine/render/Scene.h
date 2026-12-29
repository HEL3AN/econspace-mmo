#pragma once

#include "entities/EntityKind.h"
#include "core/Archetype.h"
#include "render/Lighting.h"
#include "render/Material.h"
#include "raylib.h"
#include <string>
#include <vector>

// The seam between WHAT is in the world and HOW it is shown (#35).
//
// Until now every entity drew itself: `Entity::Draw()` called raylib directly, with a
// sprite path and a vector-shape fallback baked in. With no seam there is no way to
// present the same world twice, and three consumers now need exactly that — the player
// in glyphs, an agent in text, and tests with no window at all.
//
// An entity now describes itself as a Render::Item and stops there. A backend decides
// what that becomes. The payoff is the one the constructible-world track depends on: an
// object a player invents needs no new drawing code, because it already has an archetype
// and the archetype already has a glyph.

namespace Render
{

class MaterialLibrary;

// One drawable thing, in world coordinates. Everything a backend could reasonably need
// and nothing about how it will be drawn.
struct Item
{
    int        id = 0;
    EntityKind kind = EntityKind::Unknown;

    Vector2 pos = { 0.0f, 0.0f };
    float   size = 0.0f;
    Color   color = { 255, 255, 255, 255 };

    std::string glyph = "?";                // the ASCII presentation
    std::string sprite;                     // texture name; empty means this thing has no sprite
    int         layer = 0;                  // draw order, lowest first
    GlyphStyle  style = GlyphStyle::Point;  // how the glyph occupies the object's extent

    std::string label;  // display name, for backends that show one

    // Which material shades it (#121), from its archetype. Empty draws it plain.
    std::string material;

    // Whose style it is built in (#516): a livery id from materials.json -- the culture of
    // the faction that owns it. Empty for no livery: the object's own colour, and the
    // default livery's wear and grime for a material that asks.
    std::string livery;

    // What it is made of (#122). Borrowed from the process-wide archetype registry, on the
    // same terms as `Entity::archetype_`: valid until the next Archetypes::Load, which
    // every executable calls once before building a world. Not copied, because a scene is
    // rebuilt every frame and a shape is a vector nobody is changing.
    const Shape* shape = nullptr;

    // What this item lights, from its archetype (#119). Carried on the item rather than
    // looked up, because the thing that builds the light list has items and nothing else.
    float lightRadius = 0.0f;
    float lightIntensity = 0.0f;
    bool  lightSelf = false;  // its light lights it too, and so it is never shaded

    float heading = 0.0f;    // radians; 0 for things that do not point anywhere
    float intensity = 1.0f;  // 0..1 — ore left in a belt, hull left on a ship, a looted wreck
    // World time at which this thing ends, 0 for one that stays (#618): an unstable mouth or a
    // roaming hole. `Present` turns it into `intensity` -- its life -- against the clock it is
    // given, so what is left of a hole is read on the world's own clock and nothing new crosses
    // the wire: the end was already in the layout.
    double endsAt = 0.0;
    float  ring = 0.0f;  // guide circle radius (a planet's orbit); 0 draws none
    bool   thrusting = false;

    // How settled a body is, 0..1 (#515): what a material may light its night side by. One
    // for anything nobody has said otherwise of -- the gallery, the editor -- so a card shows
    // what the material can do; the game sets it from the world (MarkSettled).
    float settled = 1.0f;
};

// Turns items into pixels, characters or lines of text. A backend may ignore any field
// it has no use for — a text projection has no use for a heading, a glyph grid has no
// use for a sprite.
class IBackend
{
public:
    virtual ~IBackend() = default;

    virtual const char* Name() const = 0;

    // The lights of the scene about to be drawn (#119). A backend with no use for them
    // ignores it: a text projection has no lit side. Given before Begin, and given empty
    // when the caller has no lights, which means "draw unlit" rather than "draw black".
    virtual void SetLighting(const Lighting&) {}

    // How the world is being looked at, and the materials that may be used (#121). A
    // material shades a fragment by where it fell relative to the object, so it needs the
    // camera to know where the object landed. A backend that draws no materials -- the
    // text projection, anything headless -- ignores both.
    virtual void SetView(const Camera2D&) {}
    virtual void SetMaterials(MaterialLibrary*) {}

    // The time anything that moves is a function of (#136, #192): the world's clock in the
    // game, so two players see one station turned the same way; the local clock anywhere
    // that has no world, like the gallery.
    virtual void SetClock(double) {}

    virtual void Begin() {}
    virtual void Draw(const Item& item) = 0;
    virtual void End() {}
};

// The one place an archetype's Visual becomes an Item. An entity calls this from
// Describe() and then overrides what only the instance knows; the gallery (#118) has no
// entity to ask and calls it directly. Having one mapping is what stops the tool used to
// judge a look from showing something the game would not.
Item FromArchetype(const Archetype& a, Vector2 pos, float size);

// Draws a scene: sorts by layer, then hands every item to the backend between Begin and
// End. Sorting here rather than in each backend is what makes `layer` mean the same
// thing in all of them.
void Present(std::vector<Item> items, IBackend& backend);

// Where the world says people live (#515): a planet with a station in its reach -- eight of
// its radii, which holds every orbit the generator gives a satellite -- is settled, more so
// for each further station, and a planet with none shows a dark night side. Read from the
// scene alone, so what a client draws and what the layout it was sent says cannot differ.
// How much of a mouth or hole is left, 0..1, from the seconds before it closes (#618): one
// from `MOUTH_FRESH_HOURS` out, falling in a straight line to nothing at the end. A mouth lives
// a day and a roaming hole four to twenty-four hours, so a young one is whole and the last
// hours show.
constexpr double MOUTH_FRESH_HOURS = 12.0;
float            MouthLife(double secondsLeft);

void MarkSettled(std::vector<Item>& items);

// The same, lit. Separate from the plain overload rather than a defaulted argument so the
// callers that genuinely have no lights -- the tests, the agent -- say so by calling the
// other one.
void Present(std::vector<Item> items, const Lighting& lighting, IBackend& backend);

// The same, told how the world is being looked at, which is what a material needs in order
// to place itself on screen (#121).
// `clock` is the world's time in seconds when there is a world (#192); left out, it is the
// local clock.
void Present(std::vector<Item> items, const Lighting& lighting, const Camera2D& view,
             IBackend& backend, double clock = -1.0);

// How large an object is drawn, in world units, when the view is `zoom` pixels to the unit
// (#426). Its own size -- except a ship, which is never drawn smaller than MIN_SHIP_PIXELS in
// radius. At the zoom a station is flown at, 0.3 to 0.4, a sixteen-unit ship is five pixels
// across and its silhouette a two-pixel dash, and a ship is the one thing on that screen a
// player has to find. A readability floor, the way a map symbol has one: nothing about what
// the ship hits or reaches changes, and it is the same for every ship whoever looks, so it
// says nothing about allegiance (#117). The instruments that frame a ship (#361) frame what is
// drawn, so they ask this too.
constexpr float MIN_SHIP_PIXELS = 10.0f;
float           ShownSize(EntityKind kind, float size, float zoom);

// Pick from the visible scene at a world point. The last object drawn there wins.
// Zero means empty space. Items without an entity id are not targets.
int Pick(const std::vector<Item>& items, Vector2 point, float zoom);

// A guide circle -- an orbit, the edge of a system -- as a one-pixel line, drawn into the
// current 2D mode (#426). Only the part of it on the target is traced, with as many corners
// as its size on screen needs. raylib's circle has thirty-six whatever the size, and an orbit
// half a million units across drawn that way is a set of straight chords thousands of units
// inside the true circle: at the zoom a planet is looked at, a straight line across the
// screen that has nothing to do with where the planet is.
void DrawGuideCircle(Vector2 centre, float radius, const Camera2D& view, Color c);

// The clock anything with no world animates by -- the gallery, the treatment's grain: the
// time since the window opened, unless frozen. A frozen clock is for pictures that have to
// come out the same twice, so that a before and an after differ only by the change (#296).
double LocalClock();
// Pins it at `seconds`; a negative value lets it run again.
void FreezeLocalClock(double seconds);

}  // namespace Render
