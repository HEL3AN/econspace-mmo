#include "core/Modules.h"

#include <algorithm>

namespace Ships
{
const char* WhyName(Why w)
{
    switch (w)
    {
        case Why::None: return "";
        case Why::NoLock: return "no lock";
        case Why::OutOfRange: return "out of range";
        case Why::NoEnergy: return "no energy";
        case Why::NoAmmo: return "no ammo";
        case Why::NoEffect: return "no effect yet";
    }
    return "";
}

void ModuleRuntime::Reset(const std::vector<ModuleSpec>& specs, const std::vector<int>& groups)
{
    specs_ = specs;
    state_.assign(specs.size(), ModuleState());
    for (size_t i = 0; i < state_.size() && i < groups.size(); ++i)
        if (groups[i] >= 1 && groups[i] <= MAX_GROUPS)
            state_[i].group = groups[i];
}

void ModuleRuntime::SetCapacitor(float capacity, float recharge)
{
    capacity_ = std::max(0.0f, capacity);
    recharge_ = std::max(0.0f, recharge);
    energy_ = capacity_;
}

void ModuleRuntime::Advance(float dt)
{
    energy_ = std::min(capacity_, energy_ + recharge_ * dt);
    for (ModuleState& m : state_)
        if (m.cycleLeft > 0.0f)
            m.cycleLeft = std::max(0.0f, m.cycleLeft - dt);
}

bool ModuleRuntime::SetOn(size_t i, bool on)
{
    if (i >= state_.size())
        return false;
    state_[i].on = on;
    if (!on)
        state_[i].why = Why::None;  // a run in progress is left to finish
    return true;
}

bool ModuleRuntime::SetGroupOn(int group, bool on, ModuleKind kind)
{
    bool any = false;
    for (size_t i = 0; i < state_.size(); ++i)
        if (specs_[i].kind == kind && state_[i].group == group)
            any = SetOn(i, on) || any;
    return any;
}

bool ModuleRuntime::SetGroup(size_t i, int group)
{
    if (i >= state_.size() || group < 1 || group > MAX_GROUPS)
        return false;
    state_[i].group = group;
    return true;
}

void ModuleRuntime::SetAllOn(ModuleKind kind, bool on)
{
    for (size_t i = 0; i < state_.size(); ++i)
        if (specs_[i].kind == kind)
            SetOn(i, on);
}

bool ModuleRuntime::AnyOn(ModuleKind kind) const
{
    for (size_t i = 0; i < state_.size(); ++i)
        if (specs_[i].kind == kind && state_[i].on)
            return true;
    return false;
}

bool ModuleRuntime::GroupOn(int group, ModuleKind kind) const
{
    bool any = false;
    for (size_t i = 0; i < state_.size(); ++i)
        if (specs_[i].kind == kind && state_[i].group == group)
        {
            if (!state_[i].on)
                return false;
            any = true;
        }
    return any;
}

void ModuleRuntime::RunEffectless()
{
    for (size_t i = 0; i < state_.size(); ++i)
    {
        const ModuleSpec& spec = specs_[i];
        if (spec.kind == ModuleKind::Weapon || spec.mines || !state_[i].on)
            continue;
        state_[i].why = Why::NoEffect;
        if (state_[i].cycleLeft <= 0.0f)
            state_[i].cycleLeft = spec.cycle;  // runs, and costs nothing until it does something
    }
}

void ModuleRuntime::ClearCycles()
{
    for (ModuleState& m : state_)
        m.cycleLeft = 0.0f;
}

void ModuleRuntime::Halt()
{
    for (ModuleState& m : state_)
    {
        m.on = false;
        m.cycleLeft = 0.0f;
        m.why = Why::None;
    }
}

std::vector<int> ModuleRuntime::Groups() const
{
    std::vector<int> out;
    for (const ModuleState& m : state_)
        out.push_back(m.group);
    return out;
}
}  // namespace Ships
