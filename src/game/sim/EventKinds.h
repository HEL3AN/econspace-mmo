#pragma once

#include "entities/AsteroidField.h"

#include <map>
#include <string>
#include <vector>

// The world's own events that leave an ore field behind (#617, documents/mining_and_fields.md),
// read from data/events.json: a registry like factions.json, where a kind is data and the code
// names none. A kind says what it needs in a system, what it leaves and how much of the region's
// ore bank it spends, how long the field lives and what the news says. Strict, as every content
// file is (#191): an unknown field, or an archetype that is not a field, is a load error.
namespace FieldEvents
{
struct Kind
{
    std::string id;
    std::string name;
    double      weight = 1.0;
    // What a system needs for it: "planet" (an Impact), "belt" (a Collision), "star" (a comet
    // falls past it), "ice" (a planet of ice, whose vent wakes).
    std::string needs;
    // What it is made of, by ore id and weight; empty for a kind that moves a belt's own ore.
    std::map<std::string, double> ores;
    double                        shareLo = 1.0, shareHi = 1.0;  // of the bank, when it spends it
    double                        moves = 0.0;  // of a belt's ore, when it moves some
    double                        hoursLo = 1.0, hoursHi = 1.0;  // its life
    double                        sizeLo = 500.0, sizeHi = 500.0;
    // A satellite of the planet it struck: its distance in planet radii, and its speed round
    // it in radians a second.
    double orbitRadius = 0.0, orbitSpeed = 0.0;
    // A body that crosses the system (a comet, #617 slice 4): the closest it comes to the star
    // as a share of the system's radius, and how far out it enters and leaves, also a share. Its
    // path is a straight line through those, at the speed that makes it last exactly as long as
    // its life and its omen; where it is at any moment is the clock's.
    bool   hasTrack = false;
    double perihelionLo = 0.15, perihelionHi = 0.35;
    double reach = 0.9;
    // How its ore follows its age, where it is not the world's own curve (a comet sublimates
    // faster than rock disperses); `curve.period` is a vent's puff, in seconds.
    bool        hasCurve = false;
    FieldCurve  curve;
    std::string field;  // what the field is called, where `title` says nothing
    // What one field of it is called, after its cause and its place (#647): `{system}`,
    // `{planet}` (or the star, for a comet) and `{letter}`, the first of A, B, C... that no
    // field of the system already goes by. Empty: `field`.
    std::string title;
    // Its omen (slice 3): a body placed `omenMinutes` before the event, which falls in from
    // `omenDistance` orbit radii further out; 0 minutes -- it happens with no warning.
    double omenMinutes = 0.0, omenDistance = 0.0;
    // What it looks like at each stretch of its life, by phase (arriving, fresh, mature,
    // scattered): archetype ids. Large ones are seen by everyone; small ones are a signature,
    // found by a scan (#346), so each look has a quiet twin with the `signature` component.
    std::map<std::string, std::string> publicLooks, signatureLooks;
    std::string                        line;  // for the news: {planet} and {system}
};

// Reads the file after the archetypes, which it is checked against. False, with Error(), and
// nothing changed when it does not read.
bool                     Load(const std::string& path);
const std::string&       Error();
const std::vector<Kind>& Kinds();
const Kind*              Find(const std::string& id);
// The name of a field of `k`: its title with the place filled in, the letter the first that
// `taken` (the names the system's fields have) does not hold. One rule for every kind, so a
// kind that is named after its place needs only a title in the data.
std::string TitleOf(const Kind& k, const std::string& system, const std::string& planet,
                    const std::vector<std::string>& taken);
// The archetype a kind's field wears in `phase`; empty if the kind has none for it.
const std::string& LookOf(const Kind& k, bool signature, const std::string& phase);
// The kind that owns an archetype among its looks, and whether it is the quiet twin; null for
// an archetype no kind names. How a field in the middle of its life finds its next look.
const Kind* KindOfLook(const std::string& archetype, bool* signature = nullptr);
// Their ids, each after a space, for a message.
std::string Names();
// What the file hashed to, so a world can say which events it was made with.
const std::string& Hash();
// For a test: kinds of its own, without a file.
void Set(const std::vector<Kind>& kinds);
}  // namespace FieldEvents
