#include <doctest/doctest.h>

#include "core/DataDir.h"
#include "core/PathUtil.h"
#include "ui/Theme.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

// A game unpacked under a folder named in Cyrillic (or any letters the code page's narrow
// strings carry): raylib hands the folder over as ANSI bytes, and std::filesystem used to throw
// "Illegal byte sequence" on them -- at start, before a window opened.

namespace
{
namespace fs = std::filesystem;

// A folder under the system temp with Cyrillic in its name, made through a wide path (the
// only honest way to make it) and removed on the way out.
struct CyrillicDir
{
    fs::path path;
    CyrillicDir()
    {
        std::random_device rd;
        const auto         stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::wstring name = L"econspace_\u0442\u0435\u0441\u0442_" + std::to_wstring(stamp) +
                                  L"_" + std::to_wstring(rd());
        std::error_code    ec;
        path = fs::temp_directory_path(ec) / name;
        fs::create_directories(path, ec);
    }
    ~CyrillicDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Whether this machine's narrow strings can name the folder at all (an English code page
// cannot: then there is no ANSI path to a Cyrillic folder to get wrong).
bool Representable(const fs::path& p)
{
    return PathUtil::ToPath(PathUtil::ToNarrow(p)) == p;
}
}  // namespace

TEST_CASE("a narrow string and a path convert both ways without throwing")
{
    CHECK(PathUtil::ToNarrow(PathUtil::ToPath("data/ui_themes/fleet.json")) ==
          "data/ui_themes/fleet.json");
    CHECK(PathUtil::ToNarrowGeneric(PathUtil::ToPath("a\\b\\c.json")) == "a/b/c.json");
    CHECK_NOTHROW(PathUtil::ToPath(std::string("bad \xff\xfe bytes")));
    CHECK(PathUtil::ToPath("").empty());
    CHECK(PathUtil::ToNarrow(fs::path()).empty());
}

TEST_CASE("the client's file lookups survive a folder with Cyrillic in its name")
{
    CyrillicDir dir;
    REQUIRE(fs::is_directory(dir.path));
    if (!Representable(dir.path))
    {
        MESSAGE("this machine's narrow code page cannot name the folder; nothing to check");
        return;
    }
    const std::string narrow = PathUtil::ToNarrowGeneric(dir.path) + "/";

    // The shipped theme, copied in, and a json file beside it.
    std::error_code ec;
    fs::create_directories(dir.path / "ui_themes", ec);
    const auto theme = fs::path("ui_themes") / (std::string(Ui::DEFAULT_THEME) + ".json");
    fs::copy_file(fs::path(TEST_DATA_DIR) / theme, dir.path / theme, ec);
    REQUIRE_FALSE(ec);
    {
        std::ofstream out(narrow + "factions.json");
        REQUIRE(out);
        out << "{}";
    }
    {
        std::ofstream out(narrow + "ui_navigation.json");
        REQUIRE(out);
        out << "{}";
    }

    // The theme listing (what the settings screen shows).
    std::string                 problems;
    std::vector<Ui::ThemeEntry> themes;
    REQUIRE_NOTHROW(themes = Ui::ListThemes(narrow + "ui_themes", &problems));
    CHECK(problems.empty());
    REQUIRE(themes.size() == 1);
    CHECK(themes[0].id == Ui::DEFAULT_THEME);

    // The data folder lookup, given that folder.
    std::string chosen;
    {
        std::string arg0 = "tester", flag = "--data", value = narrow;
        char*       argv[] = { arg0.data(), flag.data(), value.data(), nullptr };
        int         argc = 3;
        REQUIRE_NOTHROW(chosen = DataDir::Resolve(argc, argv, "test"));
        CHECK(chosen == narrow);
        CHECK(argc == 1);
    }

    // The navigation file: `exists` by the narrow name the game builds, then opened as it is.
    CHECK(fs::exists(PathUtil::ToPath(narrow + "ui_navigation.json"), ec));
    CHECK_FALSE(fs::exists(PathUtil::ToPath(narrow + "missing.json"), ec));
    std::ifstream in(narrow + "ui_navigation.json");
    CHECK(in.is_open());
}
