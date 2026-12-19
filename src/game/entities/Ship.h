#pragma once

#include "entities/Entity.h"
#include "entities/Combatant.h"
#include "entities/ShipType.h"
#include "economy/Inventory.h"
#include "economy/Resource.h"
#include <map>
#include <string>

// Holding station on something (#157). Not a one-shot order like the autopilot: it is a
// standing behaviour that keeps running until it is released, because that is what flying
// a fight or waiting at a gate actually is.
enum class HoldMode
{
    None,
    Orbit,  // circle it at a distance
    Keep,   // hold the distance without circling
    Follow  // hold the distance and match its velocity: a soft tether to something moving
            // (#298) -- keep-at-range catches up with a moving station and stops, behind
};

// Warp jump phases: aligning to the target (spin-up), the jump itself, or no warp.
enum class WarpPhase
{
    None,
    Aligning,
    Warping
};

// Player ship. Flight physics; parameters (thrust, cargo, mining) come from the
// ShipStats struct and change when switching to another ship (Refit).
//
// Two flight models: with the stabilizer (omni-thrusters cancel inertia) and
// without it (classic Newtonian inertia). Autopilot always uses the stabilizer.
class Ship : public Entity, public Combatant
{
public:
    Ship(Vector2 startPos, const ShipStats& stats);

    // Combatant: position comes from Entity (shared pos_).
    Vector2 GetPosition() const override { return pos_; }

    // Whose ship this is. The server sets it from the account name when a player joins,
    // and it travels in the snapshot so other players see a name rather than a shape
    // (#4). Empty on the client's own ship: it does not need to be told who it is.
    void SetPilotName(const std::string& n) { pilotName_ = n; }
    // The livery from the palette it is painted in (#516); empty: plain plating.
    void               SetLivery(const std::string& id) { livery_ = id; }
    const std::string& GetPilotName() const { return pilotName_; }
    std::string        GetName() const override { return pilotName_.empty() ? "Ship" : pilotName_; }

    // Control intents for the current frame (turn: -1 left, +1 right).
    void SetControls(bool thrust, float turn, bool brake);

    // Autopilot: fly to target and stop at stopDistance.
    void EngageAutopilot(Vector2 target, float stopDistance);
    void DisengageAutopilot()
    {
        apActive_ = false;
        apCarry_ = { 0.0f, 0.0f };
    }

    // Holding station on an object at a distance (#157). The target is an id rather than a
    // point because the whole purpose is to follow something that moves; the position is
    // supplied each tick by whoever is running the step, since a Ship cannot look an entity
    // up.
    void     EngageHold(HoldMode mode, int targetId, float range);
    void     ReleaseHold();
    HoldMode GetHoldMode() const { return holdMode_; }
    int      GetHoldTargetId() const { return holdTargetId_; }
    float    GetHoldRange() const { return holdRange_; }
    // Aims the autopilot at where the ship should be a moment from now. Called once a tick
    // while a hold is running and the target's position is known. The ship flies what of
    // `targetVel` the hold asks it to match plus a correction towards the ring (#309), so it
    // stays with something that moves instead of always arriving late.
    void UpdateHold(Vector2 targetPos, Vector2 targetVel = { 0.0f, 0.0f });

    // How far ahead on the circle an orbiting ship aims. Large enough that it keeps moving
    // rather than converging on a point, small enough that it does not spiral outward.
    static constexpr float ORBIT_LEAD_DEGREES = 28.0f;
    // The share of the stabilizer's push a hold plans to brake with (#309). The rest is
    // headroom for the target changing course under it.
    static constexpr float HOLD_BRAKE_SHARE = 0.5f;

    // Warp jump: fast travel to target, dropping out at dropDistance.
    // `via`, when given, is a point the warp turns at on the way -- around a body rather
    // than through it (#160, WarpPath.h). Whoever orders the warp chooses it.
    void      EngageWarp(Vector2 target, float dropDistance, bool hasVia = false,
                         Vector2 via = { 0.0f, 0.0f });
    void      CancelWarp();  // aborts warp and clamps speed back to normal max
    bool      IsWarping() const { return warpPhase_ != WarpPhase::None; }
    WarpPhase GetWarpPhase() const { return warpPhase_; }

    // Alignment phase progress (0..1, 1 means ready to jump).
    float GetWarpAlignProgress() const
    {
        if (warpPhase_ != WarpPhase::Aligning)
            return 1.0f;
        float p = 1.0f - warpAlignTimer_ / WARP_ALIGN_TIME;
        return p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
    }

    void ToggleStabilizer() { stabilizerOn_ = !stabilizerOn_; }
    bool IsStabilizerOn() const { return stabilizerOn_; }
    void SetStabilizerOn(bool on) { stabilizerOn_ = on; }  // network: sync from snapshot

    void SetMiningOn(bool on) { miningOn_ = on; }  // network: sync from snapshot

    void Stop() { velocity_ = { 0.0f, 0.0f }; }

    // Docked: carried by the station rather than flown (#298). The velocity is the
    // station's, so what the ship reports is what it is doing; nothing integrates it.
    void Carry(Vector2 pos, Vector2 vel)
    {
        pos_ = pos;
        velocity_ = vel;
    }

    // Piloting skill bonus — a multiplier on speed and maneuverability.
    void SetPilotBonus(float bonus) { pilotBonus_ = bonus; }

    // Combat system: shields absorb damage first, then the hull.
    void TakeDamage(float amount, const Ships::TypeValues& mix) override;
    using Combatant::TakeDamage;
    bool IsAlive() const override { return hull_ > 0.0f; }
    void Repair()
    {
        hull_ = maxHull_;
        armour_ = stats_.armour;
        shields_ = maxShields_;
        shieldWait_ = 0.0f;
    }
    void Teleport(Vector2 pos)
    {
        pos_ = pos;
        velocity_ = { 0.0f, 0.0f };
    }
    void  ClearCargo() { cargo_.Clear(); }
    float GetHull() const override { return hull_; }
    // For a proxy of another player's ship: the hull comes from the snapshot, and it is
    // what the glyph dims by (#4). NpcShip has the same setter for the same reason.
    void  SetHull(float h) { hull_ = h; }
    float GetMaxHull() const override { return maxHull_; }
    float GetShields() const { return shields_; }
    // The layer between the shields and the hull (#464, slice 8).
    float GetArmour() const { return armour_; }
    float GetMaxArmour() const { return stats_.armour; }
    void  SetArmour(float a) { armour_ = a; }  // a proxy's, from the snapshot
    float GetMaxShields() const { return maxShields_; }
    // Seconds left before the shield starts to refill: reset by a hit, counted down by Update
    // (#619 slice 4). Sent in the snapshot, so a client's prediction waits as long as the server.
    float GetShieldWait() const { return shieldWait_; }

    void ToggleMining() { miningOn_ = !miningOn_; }
    bool IsMiningOn() const { return miningOn_; }

    // Switch to another ship — applies the new parameters: how it flies, what it holds, how
    // much hull it has (in the same shape it was, as a share) and what it looks like.
    void             Refit(const ShipStats& stats);
    const ShipStats& GetStats() const { return stats_; }
    // What one shot of its guns takes off (#279 step 5): the design's, under a player.
    float GetDamage() const { return stats_.damage; }
    // What a volley of it is made of, by damage type (#464, slice 8).
    const Ships::TypeValues& GetMix() const { return stats_.mix; }
    // How its shots reach and aim (#619 slice 2): the design's guns, the base gun first.
    const std::vector<Ships::Gun>& GetGuns() const { return stats_.guns; }

    bool AddCargo(ResourceType type, int amount);  // false if it doesn't fit
    void RemoveCargo(ResourceType type, int amount);
    int  GetCargoAmount(ResourceType type) const { return cargo_.Amount(type); }
    int  GetCargoUsed() const { return cargo_.Used(); }
    int  GetCargoCapacity() const { return stats_.cargoCapacity; }
    // Of it, the room only mined goods may take (#572, slice 12).
    int GetOreCapacity() const { return stats_.oreCapacity; }
    // The room a unit of `type` may still take: the ore hold takes mined goods alone.
    int RoomFor(ResourceType type) const
    {
        return cargo_.Room(stats_.cargoCapacity, stats_.oreCapacity, type);
    }
    // The hold as a container (#472): what a move between containers takes from and adds to.
    // Its room is GetCargoCapacity.
    Inventory&       Hold() { return cargo_; }
    const Inventory& Hold() const { return cargo_; }

    void         Update(float dt) override;
    Render::Item Describe() const override;

    float   GetHeading() const { return heading_; }
    Vector2 GetVelocity() const { return velocity_; }
    void    SetHeading(float h) { heading_ = h; }  // for loading a save

    // Apply the authoritative ship view from the server, so the camera, the renderer and
    // the HUD reading this object reflect what the server says rather than what the client
    // predicted.
    void ApplyView(Vector2 pos, float heading, Vector2 vel, float hull, float shields,
                   float armour = 0.0f, float shieldWait = 0.0f);
    // Network client (M4e): apply the authoritative navigation state (warp/
    // autopilot) from the server. Warp/AP are server-authoritative — the client has
    // no spin-up timer of its own, it mirrors the server's; this way "bar ready" and
    // the real flight start line up (the client used to have its own drifting warp timer).
    void    ApplyNavView(int warpPhase, float warpAlignTimer, Vector2 warpTarget, float warpDrop,
                         bool warpHasVia, Vector2 warpVia, bool apActive, Vector2 apTarget,
                         float apStopDistance, int holdMode, int holdTargetId, float holdRange);
    float   GetSpeed() const;
    bool    IsAutopilotOn() const { return apActive_; }
    Vector2 GetAutopilotTarget() const { return apTarget_; }
    // Access to warp/AP state for serialization into the snapshot (server -> client).
    float   GetWarpAlignTimer() const { return warpAlignTimer_; }
    Vector2 GetWarpTarget() const { return warpTarget_; }
    float   GetWarpDrop() const { return warpDrop_; }
    bool    HasWarpVia() const { return warpHasVia_; }
    Vector2 GetWarpVia() const { return warpVia_; }
    float   GetAutopilotStopDistance() const { return apStopDistance_; }

private:
    void RunAutopilot(float dt);       // sets desiredVelocity_, turns the nose
    void RunWarp(float dt);            // warp phases: alignment and jump
    void ApplyStabilizer(float dt);    // omni-correction of velocity toward desired
    void ApplyNewtonFlight(float dt);  // classic inertia without the stabilizer

    // Effective stats including the piloting bonus.
    float MaxSpeed() const { return stats_.maxSpeed * pilotBonus_; }
    float RcsAccel() const { return stats_.rcsAccel * pilotBonus_; }
    float ThrustPower() const { return stats_.thrustPower * pilotBonus_; }

    ShipStats stats_;
    float     pilotBonus_ = 1.0f;
    // The archetype that draws its design (#279 step 5), whose shape this ship wears; null
    // draws it as `ship.player` itself, the starter. Borrowed like Entity's archetype.
    const Archetype* look_ = nullptr;

    // Combat stats. The hull is the design's (Refit); the shields are every ship's.
    float maxHull_ = 100.0f;
    float hull_ = 100.0f;
    float armour_ = 0.0f;
    float maxShields_ = 60.0f;  // the design's (Refit)
    float shields_ = 60.0f;
    float shieldWait_ = 0.0f;  // seconds until the shield starts to refill (#619 slice 4)

    float   heading_;   // heading in radians
    Vector2 velocity_;  // velocity, units/sec

    // Control intents for the frame (from SetControls).
    bool  ctrlThrust_ = false;
    float ctrlTurn_ = 0.0f;
    bool  ctrlBrake_ = false;

    bool    stabilizerOn_ = true;
    Vector2 desiredVelocity_ = { 0.0f, 0.0f };
    bool    engineActive_ = false;

    // Mining and cargo.
    bool      miningOn_ = false;
    Inventory cargo_;

    // Autopilot state.
    bool     apActive_ = false;
    bool     apArrived_ = false;
    Vector2  apTarget_ = { 0.0f, 0.0f };
    HoldMode holdMode_ = HoldMode::None;
    int      holdTargetId_ = 0;
    float    holdRange_ = 0.0f;
    float    apStopDistance_ = 0.0f;
    // A hold's feed-forward: the velocity the autopilot adds to its own, so that "at the
    // aim point" means moving with the target rather than stopped where it was (#298,
    // #309). Zero for every other kind of flight.
    Vector2 apCarry_ = { 0.0f, 0.0f };

public:
    // The warp profile (#160). A warp accelerates by a fixed share of its speed every second
    // and slows in proportion to what is left, so its length costs little time: a hop
    // between neighbouring stations and a crossing of the whole system differ by seconds,
    // which is what makes a system feel like one place. Multiplication only, per fixed
    // tick -- no exp() -- so a client built by one compiler predicts exactly what a server
    // built by another computes.
    static constexpr float WARP_ALIGN_TIME = 1.8f;      // spin-up: the window to interrupt
    static constexpr float WARP_ACCEL = 1.2f;           // share of speed gained per second
    static constexpr float WARP_ENTRY_SPEED = 2000.0f;  // the speed a warp starts from
    static constexpr float WARP_MAX_SPEED = 250000.0f;
    static constexpr float WARP_EXIT_SPEED = 1500.0f;  // the slowest the last stretch gets

private:
    // Warp state.
    WarpPhase warpPhase_ = WarpPhase::None;
    Vector2   warpTarget_ = { 0.0f, 0.0f };
    float     warpDrop_ = 0.0f;
    float     warpAlignTimer_ = 0.0f;
    float     warpPrevDist_ = 0.0f;  // progress guard (prevents getting stuck)
    bool      warpHasVia_ = false;   // still on the first leg, heading for warpVia_
    Vector2   warpVia_ = { 0.0f, 0.0f };

    std::string livery_;     // (#516)
    std::string pilotName_;  // account name, for other players' snapshots (#4)
};
