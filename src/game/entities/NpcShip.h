#pragma once

#include "entities/Entity.h"
#include "entities/Combatant.h"
#include "core/Faction.h"
#include "core/Fitting.h"
#include "core/Lock.h"
#include "core/Modules.h"
#include "economy/Resource.h"
#include <string>
#include <vector>

// NPC ship role — determines its behavior and whether it's armed.
//  Trader  — hauls cargo between points, unarmed, flees when threatened.
//  Miner   — mines at a belt, unarmed, flees.
//  Police  — patrol of a lawful faction, attacks pirates and wanted ships.
//  Pirate  — raider, attacks traders and the player.
//  Warship — faction combat ship (faction wars).
//  Guard   — a player corporation's patrol (#431 slice 12): no faction's, its corporation's;
//            it fights as that corporation's rules of engagement say.
enum class NpcRole
{
    Trader,
    Miner,
    Police,
    Pirate,
    Warship,
    Guard
};

// The role as a doctrine names it in data/ships.json ("trader", "patrol", ...).
const char* NpcRoleId(NpcRole role);

// Behavior state machine state (set by the AI pass in Game).
enum class AiState
{
    Patrol,
    Pursue,
    Flee
};

// NPC ship. Behavior is driven by role and a state machine: peaceful roles fly
// between points and flee when threatened, combat roles pursue and attack hostile
// targets. The "who counts as an enemy" decision is made by Game (which sees the
// whole world and the player) and each frame it commands the ship via
// Engage/FleeFrom/StandDown.
//
// It flies a ship design (#279 step 4): its faction's doctrine names the designs a role flies,
// the server picks one, and the ship looks like that design and is as fast, as tough and as
// well armed as its parts say. The snapshot carries the design, so a client draws the same
// ship the server simulates.
class NpcShip : public Entity, public Combatant
{
public:
    // `design` is a design id from data/ships.json. Empty, or one the catalogue does not have,
    // is the faction's first pick for the role -- what a client falls back to rather than
    // draw nothing.
    NpcShip(Vector2 pos, FactionId faction, NpcRole role, std::vector<Vector2> waypoints,
            const std::string& design = std::string());

    void                    Update(float dt) override;
    Render::Item            Describe() const override;
    std::string             GetName() const override;
    std::unique_ptr<Entity> Clone() const override { return std::make_unique<NpcShip>(*this); }

    // Combatant: position comes from Entity (shared pos_).
    Vector2 GetPosition() const override { return pos_; }

    FactionId GetFaction() const { return faction_; }
    NpcRole   GetRole() const { return role_; }
    // The design it flies; empty only when no ship catalogue is loaded.
    const std::string& GetDesign() const { return design_; }
    float              GetDamage() const { return damage_; }  // per volley: the design's
    // What a volley of it is made of, by damage type (#464, slice 8).
    const Ships::TypeValues& GetMix() const { return mix_; }
    float                    GetArmour() const { return armour_; }
    float                    GetMaxArmour() const { return maxArmour_; }
    void                     SetArmour(float a) { armour_ = a; }  // a proxy's, from the snapshot
    // How its shots reach and aim (#619 slice 2), the design's, and how it is moving: measured
    // over the last step, since an NPC's flight is not integrated from a velocity.
    const std::vector<Ships::Gun>& GetGuns() const { return guns_; }
    Vector2                        GetVelocity() const { return vel_; }
    float                          GetSpeed() const { return speed_; }
    AiState                        GetState() const { return state_; }
    bool                           IsPirate() const { return faction_ == Factions::Pirates(); }
    float GetHeading() const { return heading_; }  // heading (for snapshots/render)
    void  SetHeading(float h) { heading_ = h; }    // for proxy reconciliation

    // Stable agent id lives in the base Entity (GetId/SetId).

    // Restore state on load (hull from the save).
    void SetHull(float hull) { hull_ = (hull < 0.0f) ? 0.0f : (hull > maxHull_ ? maxHull_ : hull); }
    // Whether the ship is armed (fights). Peaceful roles only flee.
    bool IsCombatant() const
    {
        return role_ == NpcRole::Police || role_ == NpcRole::Pirate || role_ == NpcRole::Warship ||
               role_ == NpcRole::Guard;
    }

    // Combat.
    void TakeDamage(float amount, const Ships::TypeValues& mix) override;
    using Combatant::TakeDamage;
    bool  IsAlive() const override { return hull_ > 0.0f; }
    float GetHull() const override { return hull_; }
    float GetMaxHull() const override { return maxHull_; }

    // Commands from the AI pass for the current frame.
    void Engage(Vector2 targetPos);    // fly to the target and hold firing range
    void FleeFrom(Vector2 threatPos);  // run from the threat at full speed
    void StandDown();                  // no threats — resume normal work (patrol)
    // Leaving the system (#295): it turns for the gate at `gate` and flies there, whatever
    // else is going on, until the world takes it away. It is no longer the system's.
    void Leave(Vector2 gate)
    {
        leaving_ = true;
        aiPoint_ = gate;
    }
    bool IsLeaving() const { return leaving_; }
    // ...and is at the gate, to go through it.
    bool AtGate() const
    {
        const float dx = aiPoint_.x - pos_.x, dy = aiPoint_.y - pos_.y;
        return leaving_ && dx * dx + dy * dy < 1.0f;
    }

    // The faction plan this ship is the face of (#342 S6): a builder convoy's hauler or escort,
    // shown where somebody is to see it. 0 for the system's own ships. A tasked ship is the
    // plan's to count and to take away, never the system's: no recount, top-up or migration
    // touches it, and it neither fights other NPCs nor draws a station's fire -- the plan's
    // arithmetic does that, the same where nobody is. Transient, like every ship.
    void SetTask(int plan) { task_ = plan; }
    // The corporation a guard is the patrol of (#431 slice 12), by id, and what it is called
    // where it is seen ("[DH] patrol"); empty for every other ship. Server-side, and
    // transient like every ship: where nobody is, a patrol is a number in the system's
    // aggregate.
    void SetCorp(const std::string& id, const std::string& label)
    {
        corp_ = id;
        label_ = label;
    }
    const std::string& GetCorp() const { return corp_; }
    int                GetTask() const { return task_; }

    // What a hauler carries (#343): goods bought in one system for another's market. Shot down,
    // it leaves them in its wreck. A hauler on its way out carries what its trip took from this
    // market; one that came in carries it to a market station here, and has delivered it by
    // `due` (world seconds) wherever it is. Transient, like every ship: where nobody is, the
    // cargo is a number on the trip (Simulation::Migrant).
    void SetCargo(ResourceType good, int amount, double due = 0.0)
    {
        cargo_ = good;
        cargoAmount_ = amount > 0 ? amount : 0;
        cargoDue_ = due;
    }
    ResourceType GetCargo() const { return cargo_; }
    int          GetCargoAmount() const { return cargoAmount_; }
    double       GetCargoDue() const { return cargoDue_; }
    // A hauler is its home's ship on loan (#584): the system it set out from, which is short of
    // it while it is away and has it back when it has unloaded. Empty for any other ship.
    void               SetLoanHome(std::string home) { loanHome_ = std::move(home); }
    const std::string& GetLoanHome() const { return loanHome_; }
    // Where it flies from now on, picking among them as it always does.
    void SetRoute(std::vector<Vector2> waypoints)
    {
        waypoints_ = std::move(waypoints);
        PickNewTarget();
    }

    // Its guns are modules, on the same runtime a pilot's ship runs (#619 slice 3): each fires
    // at a player's cooldown (Ships::PLAYER_FIRE_INTERVAL), all of them on, from the design's
    // fit. One combat model. A ship with no catalogue to derive from keeps a single timer.
    Ships::ModuleRuntime&       Modules() { return modules_; }
    const Ships::ModuleRuntime& Modules() const { return modules_; }
    bool                        ReadyToFire() const;

    // Its lock (#619): an NPC fires only at a target it has locked, taking the lock time a
    // pilot's ship would take for the same signature, and loses it by the same rules.
    Ships::Lock&       TargetLock() { return lock_; }
    const Ships::Lock& TargetLock() const { return lock_; }
    // Begins a cycle of every weapon that was ready: a shot, or a besieger's beam, was fired.
    void ResetFireTimer();

private:
    void PickNewTarget();
    void MoveToward(Vector2 dest, float dt, float stopDist);
    void Fly(float dt);  // Update's flight, whose result Update measures a velocity from

    FactionId            faction_;
    NpcRole              role_;
    std::vector<Vector2> waypoints_;
    Vector2              target_;
    float                speed_;
    float                heading_;
    float                waitTimer_;

    AiState state_ = AiState::Patrol;
    Vector2 aiPoint_ = { 0.0f, 0.0f };  // pursuit target or threat point

    std::string             design_;
    float                   damage_ = 0.0f;  // the design's; with no catalogue it has no guns
    Ships::TypeValues       mix_{};          // what that volley is made of
    Ships::LayerTable       resist_ = Ships::NeutralTable();  // its hull line's shift on the layers
    float                   armour_ = 0.0f, maxArmour_ = 0.0f;  // a layer over the hull
    float                   maxHull_ = 60.0f;
    float                   hull_ = 60.0f;
    float                   fireTimer_ = 0.0f;  // only a ship whose design has no modules
    Ships::ModuleRuntime    modules_;
    Ships::Lock             lock_;
    std::vector<Ships::Gun> guns_;  // the design's: what its shots reach and how they aim
    Vector2                 vel_ = { 0.0f, 0.0f };
    bool                    leaving_ = false;
    int                     task_ = 0;
    std::string             loanHome_;
    std::string             corp_;
    std::string             label_;
    ResourceType            cargo_;
    int                     cargoAmount_ = 0;
    double                  cargoDue_ = 0.0;
};
