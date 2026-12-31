#include <doctest/doctest.h>

#include "core/KeyBindings.h"
#include "raylib.h"

#include <map>
#include <string>

namespace
{
using Overrides = std::map<std::string, std::string>;
}

TEST_CASE("the existing shortcuts are the default and every module has its own action (#719)")
{
    Controls::KeyBindings keys;
    CHECK(keys.Overrides().empty());
    CHECK_FALSE(keys.HasOverrides());
    for (const int key :
         { KEY_W,     KEY_S, KEY_A, KEY_D, KEY_E, KEY_X, KEY_M, KEY_C, KEY_TAB, KEY_L, KEY_F,
           KEY_SPACE, KEY_T, KEY_O, KEY_R, KEY_J, KEY_I, KEY_P, KEY_V, KEY_G,   KEY_N })
    {
        CAPTURE(key);
        CHECK(keys.Key(key) == key);
        CHECK_FALSE(keys.Label(key).empty());
        CHECK_FALSE(Controls::KeyBindings::Action(key).empty());
    }
    for (int i = 0; i < 8; ++i)
    {
        CAPTURE(i);
        CHECK(keys.Label(KEY_ONE + i) == std::to_string(i + 1));
        REQUIRE(keys.Assign(KEY_ONE + i, KEY_Q).empty());
        const Overrides expected{ { "module" + std::to_string(i + 1), "Q" } };
        CHECK(keys.Overrides() == expected);
        REQUIRE(keys.Assign(KEY_ONE + i, KEY_ONE + i).empty());
        CHECK(keys.Overrides().empty());
    }
}

TEST_CASE("a taken key names its owner and a rejected edit keeps the old binding (#719)")
{
    Controls::KeyBindings keys;
    REQUIRE(keys.Assign(KEY_G, KEY_K).empty());
    CHECK(keys.HasOverrides());
    CHECK(keys.Assign(KEY_G, KEY_K).empty());
    const auto before = keys.Overrides();
    CHECK(keys.Assign(KEY_I, KEY_K).find(keys.Action(KEY_G)) != std::string::npos);
    CHECK(keys.Assign(KEY_G, KEY_E).find(keys.Action(KEY_E)) != std::string::npos);
    CHECK(keys.Overrides() == before);
    REQUIRE(keys.Assign(KEY_I, KEY_G).empty());
    CHECK(keys.Label(KEY_I) == "G");
    CHECK(keys.Label(KEY_G) == "K");
    CHECK_FALSE(keys.Assign(KEY_G, KEY_G).empty());
    CHECK(keys.Key(KEY_G) == KEY_K);
}

TEST_CASE("text, display and steering alternatives stay available (#719)")
{
    Controls::KeyBindings keys;
    for (const int key : { KEY_UP, KEY_LEFT, KEY_DOWN, KEY_RIGHT, KEY_F1, KEY_F9, KEY_F10, KEY_F11,
                           KEY_ESCAPE, KEY_ENTER, KEY_KP_ENTER, KEY_BACKSPACE, KEY_LEFT_SHIFT,
                           KEY_RIGHT_CONTROL, KEY_LEFT_ALT })
    {
        CAPTURE(key);
        CHECK(keys.Assign(KEY_W, key).find(keys.Label(key)) != std::string::npos);
        CHECK_FALSE(keys.Assign(key, KEY_Q).empty());
        CHECK(keys.Key(key) == key);
    }
    CHECK_FALSE(keys.Assign(KEY_W, KEY_NULL).empty());
    CHECK_FALSE(keys.Assign(KEY_W, -1).empty());
    CHECK_FALSE(keys.Assign(KEY_W, 99999).empty());
    CHECK(keys.Overrides().empty());
}

TEST_CASE("a saved permutation loads as a whole, with only known changes kept (#719)")
{
    Controls::KeyBindings keys;
    const Overrides       swap{
        { "map", "I" }, { "cargo", "G" }, { "fire", "Tab" }, { "targetCycle", "Space" }
    };
    auto file = swap;
    file["removedCommand"] = "unused";
    file["dock"] = "E";
    REQUIRE(keys.Load(file));
    CHECK(keys.Overrides() == swap);
    CHECK(keys.Key(KEY_G) == KEY_I);
    CHECK(keys.Key(KEY_I) == KEY_G);
    CHECK(keys.Key(KEY_SPACE) == KEY_TAB);
    CHECK(keys.Key(KEY_TAB) == KEY_SPACE);
    REQUIRE(keys.Load({}));
    CHECK(keys.Overrides().empty());
    CHECK(keys.Key(KEY_G) == KEY_G);
    CHECK(keys.Key(KEY_SPACE) == KEY_SPACE);
}

TEST_CASE("bindings round trip through stable key names (#719)")
{
    for (const int key : { KEY_B, KEY_Z, KEY_ZERO, KEY_NINE, KEY_F2, KEY_F8, KEY_COMMA, KEY_PERIOD,
                           KEY_MINUS, KEY_EQUAL, KEY_KP_ADD })
    {
        CAPTURE(key);
        Controls::KeyBindings keys, restored;
        REQUIRE(keys.Assign(KEY_W, key).empty());
        const auto saved = keys.Overrides();
        CHECK(saved.at("thrust") == keys.Label(KEY_W));
        REQUIRE(restored.Load(saved));
        CHECK(restored.Key(KEY_W) == key);
    }
}

TEST_CASE("bad saved bindings revert the entire layout to standard keys (#719)")
{
    for (const Overrides& file :
         { Overrides{ { "map", "I" } }, Overrides{ { "dock", "K" }, { "cargo", "K" } },
           Overrides{ { "dock", "K" }, { "module8", "F11" } }, Overrides{ { "thrust", "Up" } },
           Overrides{ { "module1", "" } }, Overrides{ { "map", "Shift+G" } } })
    {
        Controls::KeyBindings keys;
        REQUIRE(keys.Assign(KEY_E, KEY_Q).empty());
        CHECK_FALSE(keys.Load(file));
        CHECK(keys.Overrides().empty());
        CHECK(keys.Key(KEY_E) == KEY_E);
    }
}
