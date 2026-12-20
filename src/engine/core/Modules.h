#pragma once

#include "core/ShipDesign.h"

#include <algorithm>
#include <string>
#include <vector>

// The module runtime (#619 slice 3, documents/combat_and_flight.md 3.5): what a ship's active
// modules are doing, one rule for a pilot's ship and an NPC's. The *list* of slots is the
// design's (Stats::modules); this is the state -- on or off, which group, how far into a cycle,
// and why a module is not running -- and the cycle's one law: **a cycle completes**. Switching a
// module off lets the run in progress finish; nothing starts after it. That is what stops
// tapping a key at the right moment being a skill and makes a pilot commit.
//
// No simulation here, no entities and no world: whoever owns the ship decides whether a module
// *may* start (a gun needs a held lock in reach) and says why not when it may not; the runtime
// keeps the clock. The capacitor is here too (#619 slice 4): one pool of energy every module's
// cycle draws on, refilling at a steady rate -- "the answer to why not everything on" -- and the
// rounds a gun has loaded. Whether a hold has a unit to load is the owner's question, as a lock is.
namespace Ships
{
inline constexpr int MAX_GROUPS = 4;  // weapon groups a pilot may split the guns into
inline constexpr int GROUP_DEFAULT = 1;

// Why a module that is on is not running a cycle, as a word a pilot reads on the slot and an
// agent reads in `observe`. "" -- nothing to say: it is running, or it is off.
enum class Why : unsigned char
{
    None = 0,
    NoLock,      // a gun with nothing locked and held to fire at
    OutOfRange,  // the lock is past this gun's reach
    NoEnergy,    // the capacitor has less than a cycle costs (#619 slice 4)
    NoAmmo,      // nothing loaded and nothing in the hold to load
    NoEffect     // a kind whose effect is a later slice's
};
const char* WhyName(Why w);

struct ModuleState
{
    bool  on = false;
    int   group = GROUP_DEFAULT;  // 1..MAX_GROUPS; meaningful for weapons
    float cycleLeft = 0.0f;       // seconds of the run in progress; 0 -- between runs
    int   rounds = 0;             // shots loaded, for a gun that fires from the hold
    Why   why = Why::None;
};

class ModuleRuntime
{
public:
    // The slots of a design, all off, in groups `groups` (by slot; missing or out of range ones
    // are group 1). Every run in progress is forgotten: a new ship starts at rest.
    void Reset(const std::vector<ModuleSpec>& specs, const std::vector<int>& groups);

    size_t             Size() const { return state_.size(); }
    const ModuleSpec&  Spec(size_t i) const { return specs_[i]; }
    const ModuleState& State(size_t i) const { return state_[i]; }

    // A cycle in progress counts down whether the module is on or not.
    void Advance(float dt);
    // On and between runs: may start one if the owner says it can.
    bool Ready(size_t i) const { return state_[i].on && state_[i].cycleLeft <= 0.0f; }
    // Begin a run: it takes its spec's cycle (a continuous module has none to take) and its
    // energy out of the capacitor -- the owner has asked `CanAfford` first.
    void Begin(size_t i)
    {
        state_[i].cycleLeft = specs_[i].cycle;
        energy_ = std::max(0.0f, energy_ - specs_[i].energy);
    }
    // The capacitor (#619 slice 4). `SetCapacitor` fills it; a ship starts full and a dock fills
    // it.
    void  SetCapacitor(float capacity, float recharge);
    void  Refill() { energy_ = capacity_; }
    float Energy() const { return energy_; }
    float Capacity() const { return capacity_; }
    float RechargeRate() const { return recharge_; }
    bool  CanAfford(size_t i) const { return energy_ + 1e-4f >= specs_[i].energy; }
    // Rounds loaded in a slot: one is fired per run; `Load` adds a unit's worth, which the owner
    // has taken out of the hold.
    bool HasRound(size_t i) const { return state_[i].rounds > 0; }
    void TakeRound(size_t i) { state_[i].rounds = std::max(0, state_[i].rounds - 1); }
    void Load(size_t i, int rounds) { state_[i].rounds += rounds; }
    void SetWhy(size_t i, Why w) { state_[i].why = w; }

    // Switching. Off never stops a run in progress; it only stops the next. Slots and groups
    // out of range do nothing and return false.
    bool SetOn(size_t i, bool on);
    bool SetGroupOn(int group, bool on, ModuleKind kind = ModuleKind::Weapon);
    bool SetGroup(size_t i, int group);
    void SetAllOn(ModuleKind kind, bool on);
    // Whether any module of the kind is on; whether group `g` has one.
    bool AnyOn(ModuleKind kind) const;
    bool GroupOn(int group, ModuleKind kind = ModuleKind::Weapon) const;
    // The modules of a kind that has no effect yet (a repairer, a hardener, a sensor: slice 6)
    // run their cycles like any other and say so; and a module that is off says nothing.
    void RunEffectless();
    // Between runs everywhere, as a ship at rest: for a test and for a refit that starts fresh.
    void ClearCycles();
    // Stops everything and forgets the runs in progress: a dock, a jump, a lost ship.
    void Halt();

    // The groups as a pilot sets them: by slot, for saving beside the design.
    std::vector<int> Groups() const;

private:
    std::vector<ModuleSpec>  specs_;
    std::vector<ModuleState> state_;
    float                    energy_ = 0.0f, capacity_ = 0.0f, recharge_ = 0.0f;
};
}  // namespace Ships
