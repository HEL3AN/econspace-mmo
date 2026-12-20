#include "entities/Ship.h"
#include "core/Archetype.h"
#include "core/World.h"
#include "render/Textures.h"
#include <algorithm>
#include <cmath>

Ship::Ship(Vector2 startPos, const ShipStats& stats)
    : Entity(startPos, 16.0f, RAYWHITE, EntityKind::PlayerShip), stats_(stats), heading_(0.0f),
      velocity_({ 0.0f, 0.0f })
{
    SetArchetype("ship.player");
    Refit(stats);
    hull_ = maxHull_;
    shields_ = maxShields_;
}

void Ship::Refit(const ShipStats& stats)
{
    const float share = maxHull_ > 0.0f ? hull_ / maxHull_ : 1.0f;
    const float armourShare = stats_.armour > 0.0f ? armour_ / stats_.armour : 1.0f;
    stats_ = stats;
    maxHull_ = stats.hull;
    hull_ = share * maxHull_;
    armour_ = armourShare * stats.armour;
    // The shield is the design's (#619 slice 4): kept as the share it was, as the hull is.
    const float shieldShare = maxShields_ > 0.0f ? shields_ / maxShields_ : 1.0f;
    maxShields_ = stats.shield;
    shields_ = shieldShare * maxShields_;
    look_ = Archetypes::ForDesign(stats.design);
    // And as big as it: drawn, picked and approached at the size an NPC flying the same
    // design is, so a Hauler is bigger than a Courier. Nothing the server decides about a
    // player's ship reads its size -- shots and docking are measured to the other object.
    if (look_ != nullptr && look_->defaultSize > 0.0f)
        size_ = look_->defaultSize;
}

Render::Item Ship::Describe() const
{
    Render::Item it = Entity::Describe();
    // `ship.player` says what a player's ship is -- its glyph, layer and name; the design
    // it flies says what it looks like (#279 step 5), so a Hauler is a hauler to everyone.
    if (look_ != nullptr)
    {
        it.shape = &look_->visual.shape;
        it.material = look_->visual.material;
    }
    it.livery = livery_;
    it.heading = heading_;
    it.thrusting = engineActive_;
    it.intensity = maxHull_ > 0.0f ? hull_ / maxHull_ : 1.0f;
    return it;
}

float Ship::GetSpeed() const
{
    return sqrtf(velocity_.x * velocity_.x + velocity_.y * velocity_.y);
}

bool Ship::AddCargo(ResourceType type, int amount)
{
    if (amount * Goods::Volume(type) > cargo_.Room(stats_.cargoCapacity, stats_.oreCapacity, type))
        return false;
    cargo_.Add(type, amount);
    return true;
}

void Ship::RemoveCargo(ResourceType type, int amount)
{
    cargo_.Remove(type, amount);
}

void Ship::ApplyView(Vector2 pos, float heading, Vector2 vel, float hull, float shields,
                     float armour, float shieldWait)
{
    armour_ = armour;
    shieldWait_ = shieldWait;
    pos_ = pos;
    heading_ = heading;
    velocity_ = vel;
    hull_ = hull;
    shields_ = shields;
}

void Ship::ApplyNavView(int warpPhase, float warpAlignTimer, Vector2 warpTarget, float warpDrop,
                        bool warpHasVia, Vector2 warpVia, bool apActive, Vector2 apTarget,
                        float apStopDistance, int holdMode, int holdTargetId, float holdRange)
{
    warpPhase_ = (WarpPhase)warpPhase;
    warpAlignTimer_ = warpAlignTimer;
    warpTarget_ = warpTarget;
    warpDrop_ = warpDrop;
    warpHasVia_ = warpHasVia;
    warpVia_ = warpVia;
    warpPrevDist_ = 1e9f;  // reset the stuck guard: the client only coasts in
    apActive_ = apActive;
    apArrived_ = false;
    apTarget_ = apTarget;
    apStopDistance_ = apStopDistance;
    holdMode_ = holdMode == 1   ? HoldMode::Orbit
                : holdMode == 2 ? HoldMode::Keep
                : holdMode == 3 ? HoldMode::Follow
                                : HoldMode::None;
    holdTargetId_ = holdTargetId;
    // Not in the snapshot: a follow re-derives it from the target on its next step, and
    // anything else must not inherit one.
    apCarry_ = { 0.0f, 0.0f };
    holdRange_ = holdRange;
}

void Ship::TakeDamage(float amount, const Ships::TypeValues& mix)
{
    // Shields first, then armour, then the hull, each at its own multiplier for what the
    // volley is made of (#464, slice 8); what a broken layer did not hold carries on.
    Ships::Pools pools{ shields_, armour_, hull_ };
    Ships::Strike(Archetypes::ShipCatalogue(), mix, stats_.resist, amount, pools);
    shields_ = pools.shield;
    armour_ = pools.armour;
    shieldWait_ = stats_.shieldDelay;  // a hit of any kind: the shield waits before it refills
    hull_ = std::max(0.0f, pools.hull);
}

void Ship::SetControls(bool thrust, float turn, bool brake)
{
    ctrlThrust_ = thrust;
    ctrlTurn_ = turn;
    ctrlBrake_ = brake;
}

void Ship::EngageAutopilot(Vector2 target, float stopDistance)
{
    apActive_ = true;
    apArrived_ = false;
    apTarget_ = target;
    apStopDistance_ = stopDistance;
    apCarry_ = { 0.0f, 0.0f };
}

void Ship::EngageHold(HoldMode mode, int targetId, float range)
{
    holdMode_ = mode;
    holdTargetId_ = targetId;
    holdRange_ = range < 1.0f ? 1.0f : range;
    apActive_ = false;  // the hold drives the autopilot from now on
    CancelWarp();
}

void Ship::ReleaseHold()
{
    holdMode_ = HoldMode::None;
    holdTargetId_ = 0;
    apCarry_ = { 0.0f, 0.0f };
}

void Ship::UpdateHold(Vector2 targetPos, Vector2 targetVel)
{
    if (holdMode_ == HoldMode::None)
        return;

    float dx = pos_.x - targetPos.x;
    float dy = pos_.y - targetPos.y;
    float dist = sqrtf(dx * dx + dy * dy);
    if (dist < 0.001f)
    {
        // Sitting exactly on top of it: pick a direction rather than dividing by zero. Any
        // direction is as good as any other and the next tick will have a real one.
        dx = 1.0f;
        dy = 0.0f;
        dist = 1.0f;
    }
    float ux = dx / dist, uy = dy / dist;

    // Where on the ring the ship is aiming. A ship heading for a point a lead angle further
    // round settles where that heading is tangent, which is the aim circle's radius times
    // cos(lead): aimed at the ring itself it circled at 0.88 of the range asked for -- 2600
    // for an orbit at 3000, as the overview said. So the aim is pushed out by exactly that.
    float aim = holdRange_;
    if (holdMode_ == HoldMode::Orbit)
        aim /= cosf(ORBIT_LEAD_DEGREES * DEG2RAD);

    // Every hold is flown as a tether (#309): the target's motion fed forward, plus a
    // correction towards the aim point, and never "arrived". Arriving stops the ship, and a
    // stopped ship beside a planet that goes 50 a second is off the ring again in seconds;
    // a keep that parked inside a tolerance of 8% of its range waited until a planet had
    // carried it 1440 out of an 18 000 ring, then lurched back at full thrust, over and
    // over. Nothing in the loop scales with the range any more (see RunAutopilot).
    //
    // What is fed forward is what the order asks the ship to hold:
    //  - follow: the distance and the bearing, so all of the target's velocity;
    //  - orbit: a circle round the target, so all of it too -- the circle is flown in the
    //    target's frame, and is the same circle whether the target moves or not;
    //  - keep: the distance only, so only the part of the velocity along the line to the
    //    target. The target slides past sideways and the ship moves no more than it must.
    Vector2 carry = targetVel;
    if (holdMode_ == HoldMode::Keep)
    {
        const float along = targetVel.x * ux + targetVel.y * uy;
        carry = { ux * along, uy * along };
    }
    if (holdMode_ == HoldMode::Orbit)
    {
        // Aim at a point further round the circle than the ship currently is, so it keeps
        // moving instead of converging; aiming *at* the ring would stop the ship on it.
        const float a = ORBIT_LEAD_DEGREES * DEG2RAD;
        const float cs = cosf(a), sn = sinf(a);
        const float rx = ux * cs - uy * sn;
        const float ry = ux * sn + uy * cs;
        ux = rx;
        uy = ry;
    }
    EngageAutopilot({ targetPos.x + ux * aim, targetPos.y + uy * aim }, 0.0f);
    apCarry_ = carry;
}

void Ship::EngageWarp(Vector2 target, float dropDistance, bool hasVia, Vector2 via)
{
    // Don't allow a target outside the system boundary — warp couldn't reach it.
    float d2 = target.x * target.x + target.y * target.y;
    float lim = World::SYSTEM_RADIUS - 5.0f;
    if (d2 > lim * lim)
    {
        float d = sqrtf(d2);
        target.x = target.x / d * lim;
        target.y = target.y / d * lim;
    }

    apActive_ = false;  // warp cancels the autopilot
    warpPhase_ = WarpPhase::Aligning;
    warpTarget_ = target;
    warpDrop_ = dropDistance;
    warpHasVia_ = hasVia;
    warpVia_ = via;
    warpAlignTimer_ = WARP_ALIGN_TIME;  // spin-up before the jump (alignment)
    warpPrevDist_ = 1e9f;
}

// Aborting warp (manual control, etc.). We clamp the huge warp speed back to the
// normal max, otherwise the ship is nearly impossible to control.
void Ship::CancelWarp()
{
    if (warpPhase_ == WarpPhase::None)
        return;
    warpPhase_ = WarpPhase::None;

    float sp = GetSpeed();
    if (sp > MaxSpeed())
    {
        float k = MaxSpeed() / sp;
        velocity_.x *= k;
        velocity_.y *= k;
    }
}

// Warp: alignment phase (nose on target, spin-up), then a high-speed jump that
// drops out at warpDrop_.
void Ship::RunWarp(float dt)
{
    // The turn: once the bend point is within this tick's step, the second leg begins.
    // Turning at the step rather than stopping on the point keeps the speed through the
    // corner; the overshoot is one tick, far inside the clearance it was placed with.
    if (warpHasVia_ && warpPhase_ == WarpPhase::Warping)
    {
        const float vx = warpVia_.x - pos_.x, vy = warpVia_.y - pos_.y;
        const float step = sqrtf(velocity_.x * velocity_.x + velocity_.y * velocity_.y) * dt;
        if (sqrtf(vx * vx + vy * vy) <= std::max(step, 1.0f))
        {
            warpHasVia_ = false;
            warpPrevDist_ = 1e9f;  // a new leg: its distance starts over
        }
    }
    const Vector2 aim = warpHasVia_ ? warpVia_ : warpTarget_;
    // What is left of the whole flight, both legs, which is what the slowing is measured on.
    const float legAfter = warpHasVia_
                               ? sqrtf((warpTarget_.x - warpVia_.x) * (warpTarget_.x - warpVia_.x) +
                                       (warpTarget_.y - warpVia_.y) * (warpTarget_.y - warpVia_.y))
                               : 0.0f;

    float dx = aim.x - pos_.x;
    float dy = aim.y - pos_.y;
    float dist = sqrtf(dx * dx + dy * dy);

    if (!warpHasVia_ && dist <= warpDrop_)
    {
        warpPhase_ = WarpPhase::None;  // drop out of warp
        velocity_ = { 0.0f, 0.0f };
        engineActive_ = false;
        return;
    }

    float dirX = dx / dist, dirY = dy / dist;
    heading_ = atan2f(dirY, dirX);  // nose locked on target

    if (warpPhase_ == WarpPhase::Aligning)
    {
        velocity_ = { 0.0f, 0.0f };
        warpAlignTimer_ -= dt;
        if (warpAlignTimer_ <= 0.0f)
            warpPhase_ = WarpPhase::Warping;
        return;
    }

    // Stuck guard: if the distance stops shrinking (hit the boundary, etc.)
    // then drop out of warp.
    if (dist >= warpPrevDist_)
    {
        warpPhase_ = WarpPhase::None;
        velocity_ = { 0.0f, 0.0f };
        engineActive_ = false;
        return;
    }
    warpPrevDist_ = dist;

    // Faster by a share of the current speed while far, slower in proportion to what is
    // left while near, never past the cap -- and never past the drop-out point in one tick.
    const float remaining = dist + legAfter - warpDrop_;
    float       speed = sqrtf(velocity_.x * velocity_.x + velocity_.y * velocity_.y);
    speed = speed < WARP_ENTRY_SPEED ? WARP_ENTRY_SPEED : speed * (1.0f + WARP_ACCEL * dt);
    speed = std::min(speed, std::max(WARP_ACCEL * remaining, WARP_EXIT_SPEED));
    speed = std::min(speed, WARP_MAX_SPEED);
    if (!warpHasVia_ && speed * dt >= remaining)
    {
        // The step that reaches the drop-out point is the arrival (#259). Stepping onto it
        // and ending on the next tick did not survive a float: far from the origin the step
        // lands a fraction of a unit short, and the warp crept that fraction for seconds at
        // a speed of nothing -- the HUD said WARP at speed 0 after the ship had arrived.
        pos_.x += dirX * remaining;
        pos_.y += dirY * remaining;
        warpPhase_ = WarpPhase::None;
        velocity_ = { 0.0f, 0.0f };
        engineActive_ = false;
        return;
    }
    velocity_ = { dirX * speed, dirY * speed };
    engineActive_ = true;
}

void Ship::Update(float dt)
{
    if (warpPhase_ != WarpPhase::None)
    {
        // Warp drives velocity directly, bypassing the normal flight models.
        RunWarp(dt);
    }
    else
    {
        if (apActive_)
        {
            RunAutopilot(dt);
        }
        else
        {
            // Manual control: turn the nose and derive desired velocity from input.
            heading_ += ctrlTurn_ * stats_.turnSpeed * dt;

            if (ctrlThrust_ && !ctrlBrake_)
                desiredVelocity_ = { cosf(heading_) * MaxSpeed(), sinf(heading_) * MaxSpeed() };
            else
                desiredVelocity_ = { 0.0f, 0.0f };
        }

        // Autopilot always flies via the stabilizer; in manual mode it's optional.
        if (stabilizerOn_ || apActive_)
            ApplyStabilizer(dt);
        else
            ApplyNewtonFlight(dt);
    }

    pos_.x += velocity_.x * dt;
    pos_.y += velocity_.y * dt;

    // Soft system boundary: keep the ship inside the radius, cancel outward
    // velocity (flying inward is still allowed).
    float distSq = pos_.x * pos_.x + pos_.y * pos_.y;
    if (distSq > World::SYSTEM_RADIUS * World::SYSTEM_RADIUS)
    {
        float d = sqrtf(distSq);
        float nx = pos_.x / d, ny = pos_.y / d;
        pos_.x = nx * World::SYSTEM_RADIUS;
        pos_.y = ny * World::SYSTEM_RADIUS;
        float vOut = velocity_.x * nx + velocity_.y * ny;
        if (vOut > 0.0f)
        {
            velocity_.x -= vOut * nx;
            velocity_.y -= vOut * ny;
        }
    }

    // Shields regenerate gradually, once the delay since the last hit has passed (#619 slice 4):
    // disengaging means something.
    if (shieldWait_ > 0.0f)
        shieldWait_ = std::max(0.0f, shieldWait_ - dt);
    else
    {
        shields_ += stats_.shieldRegen * dt;
        if (shields_ > maxShields_)
            shields_ = maxShields_;
    }
}

// Autopilot sets the desired velocity toward the target; the stabilizer handles
// canceling inertia, so there's no need to turn around to brake.
void Ship::RunAutopilot(float dt)
{
    float dx = apTarget_.x - pos_.x;
    float dy = apTarget_.y - pos_.y;
    float dist = sqrtf(dx * dx + dy * dy);

    if (holdMode_ != HoldMode::None)
    {
        // A hold (#157, #298, #309): the target's motion plus a pull towards the aim point,
        // a first-order loop around a moving point which settles on it rather than circling
        // it. Nothing in it is proportional to the range -- the pull depends on how far the
        // ship is from where it should be, not on how big the ring is -- so a hold at
        // 60 000 is the same loop as one at 500.
        //
        // The pull is the gentler of two limits: closing at 1.5 times the distance, and
        // the speed the stabilizer can still brake from with part of its push before
        // reaching the point. The first alone asks for a deceleration of 1.5 times the
        // speed, which at full speed is more than a hauler has, and it overshot.
        //
        // And it is capped so that pull and feed-forward together are within what the ship
        // can do: the feed-forward comes first, and the pull gets what is left. An orbit is
        // then a steady circle round a moving target rather than one that surges with the
        // target's motion and stalls against it. A target faster than the ship is simply
        // not kept up with.
        const float carry = sqrtf(apCarry_.x * apCarry_.x + apCarry_.y * apCarry_.y);
        Vector2     want = apCarry_;
        if (carry > MaxSpeed())
        {
            want.x *= MaxSpeed() / carry;
            want.y *= MaxSpeed() / carry;
        }
        float pull = fminf(dist * 1.5f, sqrtf(2.0f * HOLD_BRAKE_SHARE * RcsAccel() * dist));
        pull = fminf(pull, fmaxf(MaxSpeed() - carry, 0.0f));
        if (dist > 0.001f)
        {
            want.x += dx / dist * pull;
            want.y += dy / dist * pull;
        }
        desiredVelocity_ = want;

        // The nose follows the way the ship is going, once it is going anywhere.
        const float sp = sqrtf(want.x * want.x + want.y * want.y);
        if (sp > 5.0f)
        {
            float diff = atan2f(want.y, want.x) - heading_;
            while (diff > PI)
                diff -= 2.0f * PI;
            while (diff < -PI)
                diff += 2.0f * PI;
            const float step = stats_.turnSpeed * dt;
            heading_ += (fabsf(diff) <= step) ? diff : (diff > 0 ? step : -step);
        }
        return;
    }

    if (apArrived_ || dist <= apStopDistance_)
    {
        apArrived_ = true;
        desiredVelocity_ = { 0.0f, 0.0f };
        if (GetSpeed() < 12.0f)
        {
            velocity_ = { 0.0f, 0.0f };
            apActive_ = false;
        }
        return;
    }

    float dirX = dx / dist;
    float dirY = dy / dist;

    // Desired speed shrinks as the target nears — the ship brakes itself.
    float desiredSpeed = dist * 1.5f;
    if (desiredSpeed > MaxSpeed())
        desiredSpeed = MaxSpeed();
    desiredVelocity_ = { dirX * desiredSpeed, dirY * desiredSpeed };

    // The nose eases around toward the flight heading (cosmetic).
    float desired = atan2f(dirY, dirX);
    float diff = desired - heading_;
    while (diff > PI)
        diff -= 2.0f * PI;
    while (diff < -PI)
        diff += 2.0f * PI;
    float step = stats_.turnSpeed * dt;
    heading_ += (fabsf(diff) <= step) ? diff : (diff > 0 ? step : -step);
}

// Stabilizer: omni-thrusters pull velocity toward desiredVelocity_ in any
// direction, capped by the acceleration limit.
void Ship::ApplyStabilizer(float dt)
{
    float dvx = desiredVelocity_.x - velocity_.x;
    float dvy = desiredVelocity_.y - velocity_.y;
    float dvMag = sqrtf(dvx * dvx + dvy * dvy);

    float maxStep = RcsAccel() * dt;
    if (dvMag <= maxStep)
        velocity_ = desiredVelocity_;
    else
    {
        velocity_.x += dvx * (maxStep / dvMag);
        velocity_.y += dvy * (maxStep / dvMag);
    }

    // The flame burns while velocity is being corrected (accel/maneuver) OR while
    // the player holds thrust — otherwise at cruise speed (dvMag~0) it would go out.
    engineActive_ = dvMag > 20.0f || ctrlThrust_;
}

// Classic inertia: thrust only along the nose, velocity is conserved.
void Ship::ApplyNewtonFlight(float dt)
{
    if (ctrlThrust_)
    {
        Vector2 dir = { cosf(heading_), sinf(heading_) };
        velocity_.x += dir.x * ThrustPower() * dt;
        velocity_.y += dir.y * ThrustPower() * dt;
    }

    if (ctrlBrake_)
    {
        float factor = 1.0f - 1.8f * dt;
        if (factor < 0.0f)
            factor = 0.0f;
        velocity_.x *= factor;
        velocity_.y *= factor;
    }

    float speed = GetSpeed();
    if (speed > MaxSpeed())
    {
        float k = MaxSpeed() / speed;
        velocity_.x *= k;
        velocity_.y *= k;
    }

    // Light drag: without thrust the ship coasts down very slowly.
    float drag = 1.0f - 0.18f * dt;
    velocity_.x *= drag;
    velocity_.y *= drag;

    engineActive_ = ctrlThrust_;
}
