#include "ui/Theme.h"

#include "core/PathUtil.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <utility>
#include <vector>

namespace Ui
{

namespace
{
float           g_userScale = 1.0f;
bool            g_userScaleChosen = false;
float           g_chosenScale = 1.0f;  // what is saved: not a --uiscale run's
float           g_displayOverride = 0.0f;
std::string     g_theme = DEFAULT_THEME;
bool            g_lowGraphics = false;
bool            g_blur = false;
bool            g_brackets = true;
bool            g_sharePerf = true;
bool            g_colourBlind = false;
Theme::Standing g_themeStanding;  // the theme in use's own, under the palette
bool            g_goal = true;
int             g_goalLearned = 0;
float           g_paintBudget = 0.0f;  // 0: look.json's
float           g_builtBudget = 0.0f;
int             g_builtLook = -1;

std::map<std::string, std::string> g_bindings;

int Hex(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// One section of the file: every key it must have, read into the field it names. The
// section is refused if it has a key not on the list or lacks one that is.
template <typename T> using Fields = std::vector<std::pair<const char*, T*>>;

bool CheckKeys(const nlohmann::json& j, const char* section, const std::set<std::string>& known,
               std::string& error)
{
    if (!j.is_object())
    {
        error = std::string(section) + ": expected an object";
        return false;
    }
    for (auto it = j.begin(); it != j.end(); ++it)
        if (!known.count(it.key()))
        {
            error = std::string(section) + ": unknown field '" + it.key() + "'";
            return false;
        }
    for (const std::string& k : known)
        if (!j.contains(k))
        {
            error = std::string(section) + ": missing field '" + k + "'";
            return false;
        }
    return true;
}

template <typename T> std::set<std::string> Keys(const Fields<T>& f)
{
    std::set<std::string> s;
    for (const auto& p : f)
        s.insert(p.first);
    return s;
}

bool ReadColors(const nlohmann::json& j, const char* section, const Fields<Color>& f,
                std::string& error)
{
    if (!CheckKeys(j, section, Keys(f), error))
        return false;
    for (const auto& p : f)
    {
        const nlohmann::json& v = j[p.first];
        if (!v.is_string() || !ParseColor(v.get<std::string>(), *p.second))
        {
            error =
                std::string(section) + "." + p.first + ": expected \"#RRGGBB\" or \"#RRGGBBAA\"";
            return false;
        }
    }
    return true;
}

bool ReadNumbers(const nlohmann::json& j, const char* section, const Fields<float>& f,
                 std::string& error)
{
    if (!CheckKeys(j, section, Keys(f), error))
        return false;
    for (const auto& p : f)
    {
        const nlohmann::json& v = j[p.first];
        if (!v.is_number() || v.get<float>() < 0.0f)
        {
            error = std::string(section) + "." + p.first + ": expected a number, zero or more";
            return false;
        }
        *p.second = v.get<float>();
    }
    return true;
}

bool ReadStrings(const nlohmann::json& j, const char* section, const Fields<std::string>& f,
                 std::string& error)
{
    if (!CheckKeys(j, section, Keys(f), error))
        return false;
    for (const auto& p : f)
    {
        const nlohmann::json& v = j[p.first];
        if (!v.is_string() || v.get<std::string>().empty())
        {
            error = std::string(section) + "." + p.first + ": expected a path";
            return false;
        }
        *p.second = v.get<std::string>();
    }
    return true;
}

// A renderer token: one word from a short list. A word not on it is an error that names the
// words that are, so a misspelt "chamfred" is not silently drawn square.
template <typename E>
bool ReadToken(const nlohmann::json& v, const std::string& what,
               const std::vector<std::pair<const char*, E>>& words, E& out, std::string& error)
{
    std::string list;
    for (const auto& w : words)
    {
        if (v.is_string() && v.get<std::string>() == w.first)
        {
            out = w.second;
            return true;
        }
        list += (list.empty() ? "" : ", ") + std::string(w.first);
    }
    error = what + ": expected one of " + list;
    if (v.is_string())
        error += ", not '" + v.get<std::string>() + "'";
    return false;
}
}  // namespace

bool ParseColor(const std::string& s, Color& out)
{
    if ((s.size() != 7 && s.size() != 9) || s[0] != '#')
        return false;
    unsigned char c[4] = { 0, 0, 0, 255 };
    for (size_t i = 1, k = 0; i < s.size(); i += 2, k++)
    {
        const int hi = Hex(s[i]), lo = Hex(s[i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        c[k] = (unsigned char)(hi * 16 + lo);
    }
    out = { c[0], c[1], c[2], c[3] };
    return true;
}

bool ParseTheme(const nlohmann::json& j, Theme& into, std::string& error)
{
    Theme t;  // filled whole, then copied: a failure leaves `into` as it was
    t.id = into.id;
    if (!CheckKeys(
            j, "theme",
            { "name", "colors", "standing", "metrics", "fontSize", "fonts", "text", "style" },
            error))
        return false;
    if (!j["name"].is_string() || j["name"].get<std::string>().empty())
    {
        error = "name: expected what Settings calls the theme";
        return false;
    }
    t.name = j["name"].get<std::string>();

    Theme::Colors& c = t.colors;
    // Older themes use their accent for both controls and flight instruments.
    auto colors = j["colors"];
    if (colors.is_object() && !colors.contains("instrument") && colors.contains("accent"))
        colors["instrument"] = colors.at("accent");
    if (!ReadColors(colors, "colors",
                    { { "panel", &c.panel },
                      { "border", &c.border },
                      { "title", &c.title },
                      { "titleText", &c.titleText },
                      { "accent", &c.accent },
                      { "instrument", &c.instrument },
                      { "text", &c.text },
                      { "dim", &c.dim },
                      { "good", &c.good },
                      { "warn", &c.warn },
                      { "bad", &c.bad },
                      { "money", &c.money },
                      { "track", &c.track },
                      { "hover", &c.hover },
                      { "selected", &c.selected },
                      { "onAccent", &c.onAccent },
                      { "backdrop", &c.backdrop },
                      { "shade", &c.shade },
                      { "sensor", &c.sensor } },
                    error))
        return false;

    Theme::Standing& s = t.standing;
    if (!ReadColors(j["standing"], "standing",
                    { { "own", &s.own },
                      { "friendly", &s.friendly },
                      { "neutral", &s.neutral },
                      { "hostile", &s.hostile },
                      { "unowned", &s.unowned } },
                    error))
        return false;

    Theme::Metrics& m = t.metrics;
    if (!ReadNumbers(j["metrics"], "metrics",
                     { { "titleHeight", &m.titleHeight },
                       { "padding", &m.padding },
                       { "gap", &m.gap },
                       { "rowGap", &m.rowGap },
                       { "radius", &m.radius },
                       { "border", &m.border },
                       { "barHeight", &m.barHeight },
                       { "buttonHeight", &m.buttonHeight },
                       { "resizeGrip", &m.resizeGrip },
                       { "rowHeight", &m.rowHeight },
                       { "scrollbar", &m.scrollbar },
                       { "snap", &m.snap },
                       { "tabWidth", &m.tabWidth },
                       { "sidePanel", &m.sidePanel },
                       { "menuBar", &m.menuBar },
                       { "formLabel", &m.formLabel },
                       { "titleMark", &m.titleMark },
                       { "tabMark", &m.tabMark },
                       { "windowRadius", &m.windowRadius },
                       { "rowMark", &m.rowMark } },
                     error))
        return false;

    Theme::FontSizes& f = t.fontSize;
    if (!ReadNumbers(j["fontSize"], "fontSize",
                     { { "small", &f.small },
                       { "label", &f.label },
                       { "body", &f.body },
                       { "title", &f.title },
                       { "heading", &f.heading } },
                     error))
        return false;
    for (float size : { f.small, f.label, f.body, f.title, f.heading })
        if (size < 6.0f)
        {
            error = "fontSize: a size below 6 cannot be read";
            return false;
        }

    const std::vector<std::pair<const char*, FaceSpec*>> faces = { { "regular", &t.fonts.regular },
                                                                   { "strong", &t.fonts.strong },
                                                                   { "heading", &t.fonts.heading },
                                                                   { "numbers",
                                                                     &t.fonts.numbers } };
    if (!CheckKeys(j["fonts"], "fonts", Keys(faces), error))
        return false;
    for (const auto& face : faces)
    {
        const std::string     section = std::string("fonts.") + face.first;
        const nlohmann::json& fj = j["fonts"][face.first];
        if (!CheckKeys(fj, section.c_str(), { "file", "case", "tracking" }, error))
            return false;
        if (!ReadStrings({ { "file", fj["file"] } }, section.c_str(),
                         { { "file", &face.second->file } }, error) ||
            !ReadNumbers({ { "tracking", fj["tracking"] } }, section.c_str(),
                         { { "tracking", &face.second->tracking } }, error) ||
            !ReadToken(fj["case"], section + ".case",
                       { { "as-written", TextCase::AsWritten },
                         { "upper", TextCase::Upper },
                         { "sentence", TextCase::Sentence } },
                       face.second->textCase, error))
            return false;
    }

    if (!ReadNumbers(j["text"], "text",
                     { { "lineHeight", &t.text.lineHeight }, { "gamma", &t.text.gamma } }, error))
        return false;
    if (t.text.lineHeight < 1.0f || t.text.gamma < 0.5f || t.text.gamma > 3.0f)
    {
        error = "text: lineHeight is at least 1, gamma between 0.5 and 3";
        return false;
    }

    const nlohmann::json& sj = j["style"];
    Theme::Style&         st = t.style;
    if (!CheckKeys(sj, "style",
                   { "corner", "titleBar", "tabStyle", "divider", "barStyle", "shadow", "panel",
                     "glow", "blurPanel" },
                   error))
        return false;
    if (!ReadToken(sj["corner"], "style.corner",
                   { { "square", Corner::Square },
                     { "rounded", Corner::Rounded },
                     { "chamfer", Corner::Chamfer } },
                   st.corner, error) ||
        !ReadToken(sj["titleBar"], "style.titleBar",
                   { { "solid", TitleBar::Solid },
                     { "fade", TitleBar::Fade },
                     { "clear", TitleBar::Clear } },
                   st.titleBar, error) ||
        !ReadToken(sj["tabStyle"], "style.tabStyle",
                   { { "underline", TabStyle::Underline },
                     { "boxed", TabStyle::Boxed },
                     { "filled", TabStyle::Filled },
                     { "segmented", TabStyle::Segmented } },
                   st.tabs, error) ||
        !ReadToken(sj["divider"], "style.divider",
                   { { "solid", LineStyle::Solid }, { "dashed", LineStyle::Dashed } }, st.divider,
                   error) ||
        !ReadToken(sj["barStyle"], "style.barStyle",
                   { { "solid", BarStyle::Solid },
                     { "striped", BarStyle::Striped },
                     { "segmented", BarStyle::Segmented } },
                   st.bar, error) ||
        !ReadToken(
            sj["shadow"], "style.shadow",
            { { "none", Shadow::None }, { "soft", Shadow::Soft }, { "offset", Shadow::Offset } },
            st.shadow, error) ||
        !ReadToken(sj["panel"], "style.panel",
                   { { "flat", PanelStyle::Flat },
                     { "glass", PanelStyle::Glass },
                     { "overlay", PanelStyle::Overlay } },
                   st.panel, error) ||
        !ReadNumbers({ { "glow", sj["glow"] } }, "style", { { "glow", &st.glow } }, error))
        return false;
    if (st.glow > 1.0f)
    {
        error = "style.glow: between 0 and 1";
        return false;
    }
    // A colour, or null for a theme that never blurs what is behind its windows.
    st.blurs = !sj["blurPanel"].is_null();
    if (st.blurs)
    {
        if (!ReadColors({ { "blurPanel", sj["blurPanel"] } }, "style",
                        { { "blurPanel", &st.blurPanel } }, error))
            return false;
    }
    else
        st.blurPanel = { 0, 0, 0, 0 };

    into = t;
    return true;
}

bool LoadTheme(const std::string& path, Theme& into, std::string& error)
{
    std::ifstream in(path);
    if (!in)
    {
        error = "cannot open " + path;
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (j.is_discarded())
    {
        error = path + ": not valid JSON";
        return false;
    }
    Theme t;
    t.id = PathUtil::ToNarrow(PathUtil::ToPath(path).stem());
    if (!ParseTheme(j, t, error))
    {
        error = path + ": " + error;
        return false;
    }
    into = t;
    return true;
}

std::vector<ThemeEntry> ListThemes(const std::string& dir, std::string* problems)
{
    std::vector<ThemeEntry>  themes;
    std::error_code          ec;
    std::vector<std::string> paths;
    for (const auto& entry : std::filesystem::directory_iterator(PathUtil::ToPath(dir), ec))
        if (entry.path().extension() == ".json")
            paths.push_back(PathUtil::ToNarrow(entry.path()));
    std::sort(paths.begin(), paths.end());
    for (const std::string& p : paths)
    {
        Theme       t;
        std::string error;
        if (LoadTheme(p, t, error))
            themes.push_back({ t.id, t.name });
        else if (problems != nullptr)
            *problems += error + "\n";
    }
    std::stable_partition(themes.begin(), themes.end(),
                          [](const ThemeEntry& e) { return e.id == DEFAULT_THEME; });
    return themes;
}

Theme& MutableTheme()
{
    // A function's own static, not a global: UiTheme.h's colour names bind to it while
    // other files are still being initialised, and some of those read it straight away.
    static Theme theme;
    return theme;
}

const Theme& CurrentTheme()
{
    return MutableTheme();
}

float DisplayScale()
{
    if (g_displayOverride > 0.0f)
        return g_displayOverride;
    if (!IsWindowReady())
        return 1.0f;
#if defined(__APPLE__)
    // Without HIGHDPI a Mac draws in points and scales the window itself; scaling the
    // interface by the display's factor as well would do it twice.
    if (!IsWindowState(FLAG_WINDOW_HIGHDPI))
        return 1.0f;
#endif
    const Vector2 dpi = GetWindowScaleDPI();
    return dpi.x > 0.0f ? dpi.x : 1.0f;
}

void OverrideDisplayScale(float s)
{
    g_displayOverride = s;
}

float UserScale()
{
    return g_userScale;
}

void SetUserScale(float s)
{
    g_userScale = std::clamp(s, MIN_USER_SCALE, MAX_USER_SCALE);
}

float AutoUserScale(int monitorHeight, float displayScale)
{
    // The interface is laid out for 720 lines at a scale of 1; these are what a screen of
    // each common height reads well at, measured on the owner's 1080p laptop (#362).
    const float wanted = monitorHeight >= 2000   ? 2.0f
                         : monitorHeight >= 1400 ? 1.5f
                         : monitorHeight >= 1000 ? 1.25f
                                                 : 1.0f;
    const float display = displayScale > 0.0f ? displayScale : 1.0f;
    const float factor = std::max(1.0f, wanted / display);
    return std::clamp(std::round(factor * 20.0f) / 20.0f, 1.0f, MAX_USER_SCALE);  // 5% steps
}

bool UserScaleChosen()
{
    return g_userScaleChosen;
}

void ChooseUserScale(float s)
{
    SetUserScale(s);
    g_userScaleChosen = true;
    g_chosenScale = g_userScale;
}

void UseAutoUserScale(float s)
{
    SetUserScale(s);
    g_userScaleChosen = false;
}

float Scale()
{
    return g_userScale * DisplayScale();
}

float Px(float units)
{
    return std::round(units * Scale());
}

bool LoadUiSettings(const std::string& path, std::string& error)
{
    std::ifstream in(path);
    if (!in)
    {
        g_bindings.clear();
        return true;  // nothing saved yet
    }
    nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        error = path + ": not valid JSON";
        return false;
    }
    if (j.value("version", 0) > UI_SETTINGS_VERSION)
    {
        error = path + ": written by a newer build";
        return false;
    }
    // Version 1 wrote the scale whether or not the player had chosen one, and 1 is what it
    // wrote when they had not: read as a choice, it would keep a 1080p screen at 100% (#362).
    const int version = j.value("version", 0);
    if (j.contains("scale") && j["scale"].is_number() &&
        (version >= 2 || std::fabs(j["scale"].get<float>() - 1.0f) > 0.001f))
        ChooseUserScale(j["scale"].get<float>());
    if (j.contains("theme") && j["theme"].is_string() && !j["theme"].get<std::string>().empty())
        g_theme = j["theme"].get<std::string>();
    // Load the bindings together. A partial set could give two commands the same key.
    g_bindings.clear();
    const auto bindings = j.find("bindings");
    if (bindings != j.end() && bindings->is_object() &&
        std::all_of(bindings->begin(), bindings->end(),
                    [](const auto& value) { return value.is_string(); }))
        bindings->get_to(g_bindings);
    g_lowGraphics =
        j.contains("lowGraphics") && j["lowGraphics"].is_boolean() && j["lowGraphics"].get<bool>();
    if (j.contains("blur") && j["blur"].is_boolean())
        g_blur = j["blur"].get<bool>();
    if (j.contains("brackets") && j["brackets"].is_boolean())
        g_brackets = j["brackets"].get<bool>();
    if (j.contains("sharePerf") && j["sharePerf"].is_boolean())
        g_sharePerf = j["sharePerf"].get<bool>();
    if (j.contains("colourBlind") && j["colourBlind"].is_boolean())
        SetColourBlindSetting(j["colourBlind"].get<bool>());
    if (j.contains("paintBudget") && j["paintBudget"].is_number())
        SetPaintBudgetSetting(j["paintBudget"].get<float>());
    if (j.contains("builtBudget") && j["builtBudget"].is_number())
        SetBuiltBudgetSetting(j["builtBudget"].get<float>());
    if (j.contains("builtLook") && j["builtLook"].is_number_integer())
        SetBuiltLookSetting(j["builtLook"].get<int>());
    if (j.contains("goal") && j["goal"].is_boolean())
        g_goal = j["goal"].get<bool>();
    if (j.contains("goalLearned") && j["goalLearned"].is_number_integer())
        g_goalLearned = std::max(0, j["goalLearned"].get<int>());
    return true;
}

float Contrast(Color a, Color b)
{
    // Relative luminance, from sRGB through the standard's linear segment.
    auto lum = [](Color c)
    {
        auto lin = [](unsigned char v)
        {
            const double x = v / 255.0;
            return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
    };
    const double la = lum(a), lb = lum(b);
    return (float)((std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05));
}

Color Over(Color top, Color under)
{
    const float a = top.a / 255.0f;
    auto        mix = [a](unsigned char t, unsigned char u)
    { return (unsigned char)std::lround(t * a + u * (1.0f - a)); };
    return { mix(top.r, under.r), mix(top.g, under.g), mix(top.b, under.b), 255 };
}

Color Faded(Color c, float alpha)
{
    c.a = (unsigned char)std::clamp((float)c.a * alpha, 0.0f, 255.0f);
    return c;
}

Color SurfaceColor(const Theme& t, bool instrument)
{
    return instrument || t.style.panel == PanelStyle::Overlay ? Faded(t.colors.backdrop, 0.88f)
                                                              : t.colors.panel;
}

Color HudShadowColor(const Theme& t)
{
    return Faded(t.colors.backdrop, 0.86f);
}

Color CommandFill(const Theme& t, bool hot, bool selected, bool enabled)
{
    const auto& c = t.colors;
    if (t.style.panel != PanelStyle::Overlay)
        return !enabled ? Faded(c.title, 0.45f) : hot ? c.hover : selected ? c.selected : c.title;
    if (!enabled)
        return Faded(c.accent, 0.025f);
    if (selected)
        return Faded(c.accent, hot ? 0.19f : 0.14f);
    return hot ? c.hover : Faded(c.accent, 0.055f);
}

const Theme::Standing& ColourBlindStanding()
{
    // Orange against blue, light against dark: the pair deuteranopia, protanopia and
    // tritanopia all keep apart. "Own" is white, the one standing nothing else is near;
    // neutral and unowned are greys a step apart in lightness. Each is 4.5:1 or better on
    // every shipped panel (theme_tests.cpp).
    static const Theme::Standing palette{
        { 244, 246, 248, 255 },  // own: white
        { 86, 170, 245, 255 },   // friendly: blue
        { 190, 190, 190, 255 },  // neutral: light grey
        { 255, 158, 44, 255 },   // hostile: orange
        { 165, 165, 165, 255 },  // unowned: grey
    };
    return palette;
}

bool ColourBlindSetting()
{
    return g_colourBlind;
}

void SetColourBlindSetting(bool on)
{
    g_colourBlind = on;
    MutableTheme().standing = on ? ColourBlindStanding() : g_themeStanding;
}

void AdoptStanding()
{
    g_themeStanding = MutableTheme().standing;
    if (g_colourBlind)
        MutableTheme().standing = ColourBlindStanding();
}

bool LowGraphicsSetting()
{
    return g_lowGraphics;
}

void SetLowGraphicsSetting(bool on)
{
    g_lowGraphics = on;
}

bool BlurSetting()
{
    return g_blur;
}

void SetBlurSetting(bool on)
{
    g_blur = on;
}

namespace
{
// Zero is "the look's own"; anything else is a choice, kept inside what a screen can use.
float BudgetChoice(float mp)
{
    return mp <= 0.0f ? 0.0f : std::min(std::max(mp, MIN_PAINT_BUDGET), MAX_PAINT_BUDGET);
}
}  // namespace

float PaintBudgetSetting()
{
    return g_paintBudget;
}

void SetPaintBudgetSetting(float mp)
{
    g_paintBudget = BudgetChoice(mp);
}

float BuiltBudgetSetting()
{
    return g_builtBudget;
}

void SetBuiltBudgetSetting(float mp)
{
    g_builtBudget = BudgetChoice(mp);
}

int BuiltLookSetting()
{
    return g_builtLook;
}

void SetBuiltLookSetting(int look)
{
    g_builtLook = look < 0 ? -1 : std::min(look, 4);
}

bool BracketSetting()
{
    return g_brackets;
}

void SetBracketSetting(bool on)
{
    g_brackets = on;
}

bool SharePerfSetting()
{
    return g_sharePerf;
}

void SetSharePerfSetting(bool on)
{
    g_sharePerf = on;
}

bool GoalSetting()
{
    return g_goal;
}

void SetGoalSetting(bool on)
{
    g_goal = on;
}

int GoalLearned()
{
    return g_goalLearned;
}

void SetGoalLearned(int n)
{
    g_goalLearned = std::max(0, n);
}

const std::string& ThemeSetting()
{
    return g_theme;
}

void SetThemeSetting(const std::string& id)
{
    g_theme = id.empty() ? std::string(DEFAULT_THEME) : id;
}

const std::map<std::string, std::string>& BindingSettings()
{
    return g_bindings;
}

void SetBindingSettings(const std::map<std::string, std::string>& bindings)
{
    g_bindings = bindings;
}

bool SaveUiSettings(const std::string& path)
{
    nlohmann::json j;
    j["version"] = UI_SETTINGS_VERSION;
    if (g_userScaleChosen)
        j["scale"] = g_chosenScale;
    j["theme"] = g_theme;
    if (!g_bindings.empty())
        j["bindings"] = g_bindings;
    j["lowGraphics"] = g_lowGraphics;
    j["blur"] = g_blur;
    j["brackets"] = g_brackets;
    j["sharePerf"] = g_sharePerf;
    j["colourBlind"] = g_colourBlind;
    if (g_paintBudget > 0.0f)
        j["paintBudget"] = g_paintBudget;
    if (g_builtBudget > 0.0f)
        j["builtBudget"] = g_builtBudget;
    if (g_builtLook >= 0)
        j["builtLook"] = g_builtLook;
    j["goal"] = g_goal;
    j["goalLearned"] = g_goalLearned;
    std::ofstream out(path);
    if (!out)
        return false;
    out << j.dump(4) << "\n";
    return (bool)out;
}

}  // namespace Ui
