#include "core/KeyBindings.h"

#include "raylib.h"

#include <set>
#include <string_view>

namespace Controls
{
namespace
{
// The id is stable even if the wording in Settings changes.
constexpr struct
{
    int         original;
    const char* id;
    const char* action;
} COMMANDS[] = { { KEY_W, "thrust", "Thrust" },
                 { KEY_S, "brake", "Brake" },
                 { KEY_A, "turnLeft", "Turn left" },
                 { KEY_D, "turnRight", "Turn right" },
                 { KEY_E, "dock", "Dock" },
                 { KEY_X, "stabiliser", "Stabiliser" },
                 { KEY_M, "mine", "Mining laser" },
                 { KEY_C, "camera", "Recenter camera" },
                 { KEY_TAB, "targetCycle", "Cycle targets" },
                 { KEY_L, "lock", "Lock target" },
                 { KEY_F, "guns", "Toggle guns" },
                 { KEY_SPACE, "fire", "Fire group 1" },
                 { KEY_ONE, "module1", "Module 1" },
                 { KEY_TWO, "module2", "Module 2" },
                 { KEY_THREE, "module3", "Module 3" },
                 { KEY_FOUR, "module4", "Module 4" },
                 { KEY_FIVE, "module5", "Module 5" },
                 { KEY_SIX, "module6", "Module 6" },
                 { KEY_SEVEN, "module7", "Module 7" },
                 { KEY_EIGHT, "module8", "Module 8" },
                 { KEY_T, "target", "Target" },
                 { KEY_O, "overview", "Overview" },
                 { KEY_R, "radar", "Radar" },
                 { KEY_J, "missions", "Missions" },
                 { KEY_I, "cargo", "Cargo" },
                 { KEY_P, "scanner", "Scanner" },
                 { KEY_V, "sensors", "Sensors" },
                 { KEY_G, "map", "Galaxy map" },
                 { KEY_N, "nameSystem", "Name a system" } };

bool Printable(int key)
{
    return (key >= KEY_A && key <= KEY_Z) || (key >= KEY_ZERO && key <= KEY_NINE) ||
           key == KEY_COMMA || key == KEY_PERIOD || key == KEY_MINUS || key == KEY_EQUAL;
}

constexpr struct
{
    int         key;
    const char* label;
} SPECIAL[] = { { KEY_SPACE, "Space" }, { KEY_TAB, "Tab" }, { KEY_KP_ADD, "Num+" },
                { KEY_F2, "F2" },       { KEY_F3, "F3" },   { KEY_F4, "F4" },
                { KEY_F5, "F5" },       { KEY_F6, "F6" },   { KEY_F7, "F7" },
                { KEY_F8, "F8" } };

int ReadKey(std::string_view label)
{
    if (label.size() == 1 && Printable(label[0]))
        return label[0];
    for (const auto& entry : SPECIAL)
        if (label == entry.label)
            return entry.key;
    return KEY_NULL;
}

std::string KeyName(int key)
{
    if (Printable(key))
        return std::string(1, (char)key);
    for (const auto& entry : SPECIAL)
        if (key == entry.key)
            return entry.label;
    if (key >= KEY_F1 && key <= KEY_F12)
        return "F" + std::to_string(key - KEY_F1 + 1);
    switch (key)
    {
        case KEY_UP: return "Up";
        case KEY_DOWN: return "Down";
        case KEY_LEFT: return "Left";
        case KEY_RIGHT: return "Right";
        case KEY_ESCAPE: return "Esc";
        case KEY_ENTER: return "Enter";
        case KEY_KP_ENTER: return "Num Enter";
        case KEY_BACKSPACE: return "Backspace";
        case KEY_LEFT_SHIFT:
        case KEY_RIGHT_SHIFT: return "Shift";
        case KEY_LEFT_CONTROL:
        case KEY_RIGHT_CONTROL: return "Ctrl";
        case KEY_LEFT_ALT:
        case KEY_RIGHT_ALT: return "Alt";
        default: return "Key " + std::to_string(key);
    }
}
}  // namespace

int KeyBindings::Key(int original) const
{
    const auto it = keys_.find(original);
    return it == keys_.end() ? original : it->second;
}

std::string KeyBindings::Label(int original) const
{
    return KeyName(Key(original));
}

std::string KeyBindings::Action(int original)
{
    for (const auto& command : COMMANDS)
        if (command.original == original)
            return command.action;
    return {};
}

std::string KeyBindings::Assign(int original, int key)
{
    if (Action(original).empty())
        return KeyName(original) + " is fixed.";
    const std::string label = KeyName(key);
    if (ReadKey(label) == KEY_NULL)
        return label + " is reserved.";
    for (const auto& command : COMMANDS)
        if (command.original != original && Key(command.original) == key)
            return std::string(command.action) + " already uses " + label + ".";
    if (original == key)
        keys_.erase(original);
    else
        keys_[original] = key;
    return {};
}

std::map<std::string, std::string> KeyBindings::Overrides() const
{
    std::map<std::string, std::string> out;
    for (const auto& command : COMMANDS)
        if (Key(command.original) != command.original)
            out.emplace(command.id, Label(command.original));
    return out;
}

bool KeyBindings::Load(const std::map<std::string, std::string>& overrides)
{
    // A swap is valid even though neither action can move to the other key on its own.
    keys_.clear();
    std::map<int, int> next;
    std::set<int>      used;
    for (const auto& command : COMMANDS)
    {
        const auto it = overrides.find(command.id);
        const int  key = it == overrides.end() ? command.original : ReadKey(it->second);
        if (key == KEY_NULL || !used.insert(key).second)
            return false;
        if (key != command.original)
            next[command.original] = key;
    }
    keys_.swap(next);
    return true;
}

}  // namespace Controls
