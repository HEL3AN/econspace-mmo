#pragma once

#include "entities/EntityKind.h"
#include "core/Archetype.h"
#include "render/Scene.h"
#include "raylib.h"
#include <memory>
#include <optional>
#include <string>

// Where a satellite is: around which planet, how far out, how fast and from where (#210).
// An object whose place is in a planet's path belongs to the planet rather than being moved
// out of its way. `planet` is the planet's index in its system's "planets" array -- the
// position in the file, so the data says it without knowing entity ids.
struct Orbit
{
    int   planet = 0;
    float radius = 0.0f;  // from the planet's centre
    float speed = 0.0f;   // along the circle, units per second, as a planet's orbitSpeed
    float phase = 0.0f;   // radians at world time zero
    // A body still falling in (#617): until `arriveAt` it is `fallFrom` units further out than
    // `radius`, nearer by the square of the time left over `fallSecs`, on the line the orbit
    // will have it on at that instant -- so the omen of an impact is f(time) like the rest and
    // meets the orbit with no jump. 0: it was always in orbit.
    double arriveAt = 0.0;
    double fallSecs = 0.0;
    float  fallFrom = 0.0f;
};

// A body on its way through the system (#617 slice 4, a comet): a straight line at a steady
// velocity, where it stood at world time `at`. Its place is `from + vel * (time - at)` -- a
// function of the clock like an orbit, never a sum of ticks, so a comet is where it is for
// whoever asks and nothing about its motion crosses the wire but the snapshot's position.
struct Track
{
    Vector2 from = { 0.0f, 0.0f };
    Vector2 vel = { 0.0f, 0.0f };  // units a second
    double  at = 0.0;
};

// Base class for everything that exists in space and knows how to draw itself:
// star, planet, station, ship. Only subclasses are instantiated.
class Entity
{
public:
    Entity(Vector2 pos, float size, Color color, EntityKind kind = EntityKind::Unknown);

    // Virtual: subclasses are deleted through an Entity* pointer.
    virtual ~Entity() = default;

    virtual void Update(float dt);

    // Describes itself to a renderer instead of drawing itself (#35). The base fills in
    // everything that comes from the entity and its archetype; a subclass overrides only
    // to add what it alone knows — a planet's orbit, how much ore a belt has left, which
    // way a ship is pointing.
    virtual Render::Item Describe() const;

    virtual std::string GetName() const { return "Object"; }

    // Client proxy: a copy for client-side rendering from the snapshot/layout
    // (M4c). World entities override this; others return nullptr.
    virtual std::unique_ptr<Entity> Clone() const { return nullptr; }

    Vector2 GetPosition() const { return pos_; }
    void    SetPosition(Vector2 p) { pos_ = p; }  // for reconciling the proxy from a snapshot
    float   GetSize() const { return size_; }
    Color   GetColor() const { return color_; }

    // What this object is. Set once by the subclass constructor rather than probed with
    // dynamic_cast: the answer never changes, and asking costs nothing.
    EntityKind GetKind() const { return kind_; }

    // What this object CAN DO, from the registry (#34). Null when the archetype file has
    // not been loaded or names no archetype for this object, which is why every caller
    // asks through Has() rather than dereferencing.
    const Archetype* GetArchetype() const { return archetype_; }

    // Looks the archetype up by id and remembers it. Takes the id rather than a pointer so
    // that a miss can say *what* was missing: a null archetype is otherwise completely
    // silent, and an object with no glyph and no components looks like one nobody
    // finished rather than like a bug (#127).
    void SetArchetype(const std::string& id);

    // The question simulation passes actually want to ask. "Everything dockable within
    // range" survives a player inventing a new kind of dock; "everything that is a
    // Station" does not.
    bool Has(Component c) const { return archetype_ != nullptr && archetype_->Has(c); }

    // Stable entity id within the galaxy (for snapshots/network selection, track M).
    // 0 means unassigned; assigned on materialization/spawn from the agent counter.
    int  GetId() const { return id_; }
    void SetId(int id) { id_ = id; }

    // Who put it there (#38): an account name, or empty for the world itself -- everything
    // a data file or the generator made. The server sets it; what an owner may do with
    // the object is a rule of the simulation, not of the object.
    const std::string& GetOwner() const { return owner_; }
    void               SetOwner(const std::string& owner) { owner_ = owner; }

    // A satellite's orbit, or nothing for an object that stands still (#210).
    const std::optional<Orbit>& GetOrbit() const { return orbit_; }
    void                        SetOrbit(const Orbit& o) { orbit_ = o; }
    // A body on a path through the system, or nothing (#617 slice 4).
    const std::optional<Track>& GetTrack() const { return track_; }
    void                        SetTrack(const Track& t) { track_ = t; }

protected:
    Vector2              pos_;
    float                size_;
    Color                color_;
    EntityKind           kind_ = EntityKind::Unknown;
    int                  id_ = 0;
    std::optional<Orbit> orbit_;
    std::optional<Track> track_;
    std::string          owner_;
    // Borrowed from the process-wide registry. Valid until the next Archetypes::Load(),
    // which every executable calls once at startup, before any world is built.
    const Archetype* archetype_ = nullptr;
};
