#pragma once

#include <map>
#include <string>

namespace Controls
{

// Use the original raylib key to name an action in the client. A lookup never follows a
// second binding. Shift variants share their base key and the arrow keys stay available.
class KeyBindings
{
public:
    int                Key(int original) const;
    std::string        Label(int original) const;
    static std::string Action(int original);

    // A refused change names the conflict and leaves the old binding intact.
    std::string Assign(int original, int key);

    // Only deviations from the defaults go to ui_settings.json. Load({}) resets them.
    // Unknown actions are ignored. An invalid known binding restores all defaults.
    std::map<std::string, std::string> Overrides() const;
    bool                               HasOverrides() const { return !keys_.empty(); }
    bool                               Load(const std::map<std::string, std::string>& overrides);

private:
    std::map<int, int> keys_;
};

}  // namespace Controls
