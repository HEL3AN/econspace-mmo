#pragma once

#include "render/BuiltLook.h"
#include "render/TreatmentConfig.h"
#include "ui/Theme.h"
#include <algorithm>

// The choices in force for a frame, shared by drawing and performance reports. Low (#363)
// overrides the two settings files in memory so the player can always go back to either
// a custom look or the one the game shipped with.
struct GraphicsSettings
{
    bool  treatment;
    bool  blur;
    int   builtLook;
    float paintBudget, builtBudget;  // million pixels
};

inline GraphicsSettings CurrentGraphics(const Render::TreatmentConfig& look)
{
    const bool low = Ui::LowGraphicsSetting();
    auto       budget = [low](float choice, float fallback)
    {
        const float mp = choice > 0.0f ? choice : fallback;
        // The laptop budget, or less if the player already asked for less.
        return low ? std::min(mp, 0.5f) : mp;
    };
    const int built = Ui::BuiltLookSetting();
    return { !low && look.enabled, !low && Ui::BlurSetting(),
             low ? Render::BuiltLook::PLAIN : (built >= 0 ? built : look.builtLook),
             budget(Ui::PaintBudgetSetting(), look.paintBudget),
             budget(Ui::BuiltBudgetSetting(), look.builtBudget) };
}
