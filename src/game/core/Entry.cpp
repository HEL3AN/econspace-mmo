#include "core/Entry.h"

#include "core/DataDir.h"
#include "core/EntryMenu.h"
#include "core/ErrorScreen.h"
#include "core/Game.h"
#include "core/LocalServer.h"
#include "core/PathUtil.h"
#include "core/ServerList.h"
#include "core/UserDir.h"
#include "core/Version.h"
#include "net/Tcp.h"
#include "sim/Auth.h"
#include "ui/Focus.h"
#include "ui/Input.h"
#include "ui/UiTheme.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <memory>
#include <string>

namespace Entry
{
namespace
{
using namespace std::chrono_literals;
using Ui::Face;

enum class Screen
{
    Home,
    Servers,
    Form,
    Forget,
    Settings,
    Quit,
    Busy
};

// The only ephemeral part of a login. It never goes to the recent list or to argv.
struct Login
{
    Server      server;
    std::string secret, invite;
    bool        remember = true;
};

struct Result
{
    std::unique_ptr<Net::TcpConnection> connection;
    std::string                         error;
};

Result Connect(LocalServer& local, const Login& login, const std::atomic<bool>& cancel)
{
    Result      result;
    const auto& s = login.server;
    if (cancel || (s.local && !local.Start(result.error)))
        return result;
    // Esc may have been pressed while the local world was starting.
    if (cancel)
        return result;
    const auto port = s.local ? local.Port() : static_cast<unsigned short>(std::stoi(s.port));
    auto       conn = Net::Dial(s.local ? "127.0.0.1" : s.host, port, 10, &result.error);
    if (conn && !cancel &&
        Auth::ClientHandshake(*conn, s.pilot, login.secret, 10, result.error, login.invite))
        result.connection = std::move(conn);
    else if (s.local)
    {
        conn.reset();
        local.Stop();
    }
    return result;
}

void Background(const Page& p, Texture2D texture)
{
    ClearBackground({ 6, 9, 11, 255 });
    if (texture.id)
    {
        const float k = std::max(p.w / texture.width, p.h / texture.height);
        const float w = texture.width * k, h = texture.height * k;
        DrawTexturePro(texture, { 0, 0, (float)texture.width, (float)texture.height },
                       { (p.w - w) * .55f, (p.h - h) * .5f, w, h }, {}, 0, WHITE);
    }
    if (!Ui::LowGraphicsSetting())
    {
        const double time = GetTime();
        for (int i = 1; i <= 116; ++i)
        {
            const float x = static_cast<float>(
                std::fmod(i * .618034 + time * (.00068 + (i % 6) * .00014), 1.0));
            const float y = (i * 313 % 127) / 127.f;
            if (x < .38f && x + y < 1.28f)
                DrawCircleV({ x * p.w, y * p.h }, .55f + .27f * (i % 3),
                            { 170, 198, 217, (unsigned char)(102 + 64 * std::sin(time * .8 + i)) });
        }
    }
    DrawRectangleGradientH(0, 0, (int)(p.w * .57f), (int)p.h, { 4, 7, 10, 170 }, { 4, 7, 10, 0 });
    DrawRectangleGradientV(0, (int)(p.h * .8f), (int)p.w, (int)(p.h * .2f), { 4, 7, 10, 0 },
                           { 4, 7, 10, 190 });
    if (p.w < 1.55f * p.h)
        DrawRectangleGradientH(0, 0, (int)(p.w * .73f), (int)p.h, { 4, 7, 10, 223 },
                               { 4, 7, 10, 0 });
}

bool Accept()
{
    return IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
}

class Arrival
{
public:
    explicit Arrival(bool preview);
    ~Arrival();
    void StartAt(const std::string& id);
    void Draw();
    void Advance();
    bool Done() const { return quit_; }

private:
    Screen              screen_ = Screen::Home;
    Screen              from_ = Screen::Home;
    int                 selected_ = 0;
    int                 saved_ = -1;
    bool                quit_ = false, showInvite_ = false, showSecret_ = false, stopping_ = false,
                        quitAfterSave_ = false;
    std::atomic<bool>   cancel_{ false };
    std::string         loginError_;
    std::string         nextTheme_;
    std::string         error_, status_, file_, settingsPath_;
    bool                listWritable_ = false, settingsWritable_ = false;
    ServerList          recent_;
    Login               login_;
    LocalServer         local_;
    std::future<Result> pending_;
    Texture2D           texture_{};

    void Load();
    void Unload();
    void Change(Screen screen, int selected = 0);
    void Return();
    void BeginLogin(Server server, int index = -1);
    void Submit();
    void StopLocal();
    void Retry();
    void Store();
    void Home();
    void Servers(const Page& p);
    void Form(const Page& p);
    void Settings(const Page& p);
    void Navigate(int count);
    void Field(const Page& p, int id, Rectangle box, const std::string& name, std::string& value,
               size_t limit, bool mask = false);
    bool Action(const Page& p, int id, float y, const std::string& label, bool primary = false,
                Symbol icon = Symbol::Next);
};

Arrival::Arrival(bool preview)
{
    listWritable_ = preview;
    const auto dir = preview ? std::filesystem::path{} : UserDir::Path();
    if (!dir.empty() && !preview)
    {
        file_ = PathUtil::ToNarrow(dir / "servers.json");
        listWritable_ = recent_.Load(file_);
    }
    if (!listWritable_ && !preview)
        status_ = "Saved servers unavailable. You can still enter an address.";
    settingsPath_ = std::string(GetApplicationDirectory()) + "ui_settings.json";
    Load();
}
Arrival::~Arrival()
{
    cancel_ = true;
    if (pending_.valid())
        pending_.get();
    local_.Stop();
    Unload();
}

void Arrival::Load()
{
    std::string why;
    settingsWritable_ = Ui::LoadUiSettings(settingsPath_, why);
    if (!settingsWritable_)
        TraceLog(LOG_WARNING, "UI settings: %s", why.c_str());
    if (!Ui::UserScaleChosen())
        Ui::UseAutoUserScale(
            Ui::AutoUserScale(GetMonitorHeight(GetCurrentMonitor()), Ui::DisplayScale()));
    Ui::LoadAssets(DataDir::Path(), Ui::ThemeSetting());
    texture_ = LoadTexture((DataDir::Path() + "ui/arrival.jpg").c_str());
    if (texture_.id)
        SetTextureFilter(texture_, TEXTURE_FILTER_BILINEAR);
}
void Arrival::Unload()
{
    if (texture_.id)
        UnloadTexture(texture_);
    texture_ = {};
    Ui::UnloadAssets();
}

void Arrival::Change(Screen screen, int selected)
{
    screen_ = screen;
    selected_ = selected;
    error_.clear();
    if (screen == Screen::Home || screen == Screen::Servers)
        login_ = {};
}
void Arrival::BeginLogin(Server server, int index)
{
    from_ = screen_;
    saved_ = index;
    showInvite_ = showSecret_ = false;
    login_ = {};
    login_.server = std::move(server);
    login_.remember = listWritable_;
    Change(Screen::Form, login_.server.local ? (index < 0 ? 0 : 1) : (index < 0 ? 0 : 3));
}

void Arrival::StartAt(const std::string& id)
{
    if (id == "settings")
        Change(Screen::Settings);
    if (id == "connect" || id == "local")
    {
        Server s;
        s.local = id == "local";
        BeginLogin(s);
    }
}

void Arrival::Return()
{
    if (screen_ == Screen::Busy)
    {
        cancel_ = !stopping_;
        return;
    }
    if (screen_ == Screen::Forget)
    {
        Change(Screen::Form);
        return;
    }
    if (screen_ == Screen::Form)
    {
        Change(from_);
        return;
    }
    Change(screen_ == Screen::Home ? Screen::Quit : Screen::Home);
}

void Arrival::Home()
{
    const auto&      items = recent_.Items();
    const bool       fresh = items.empty();
    std::vector<Row> rows{ { fresh ? "Connect" : "Continue", Symbol::Next } };
    if (!fresh)
        rows.push_back({ "Choose server", Symbol::Servers });
    rows.push_back({ "Local server", Symbol::Local });
    rows.push_back({ "Settings", Symbol::Settings });
    rows.push_back({ "Quit game", Symbol::Quit });
    const std::string sub =
        fresh ? "Enter a server address" : items[0].pilot + "   /   " + items[0].Address();
    const int choice = Menu(selected_, rows, sub, status_,
                            std::string(Version::NUMBER) + "   " + Version::CODENAME);
    if (choice < 0)
        return;
    switch (rows[choice].icon)
    {
        case Symbol::Next:
            if (fresh)
                BeginLogin({});
            else
                BeginLogin(items.front(), 0);
            break;
        case Symbol::Servers: Change(Screen::Servers); break;
        case Symbol::Local:
        {
            Server local;
            local.local = true;
            const auto it =
                std::find_if(items.begin(), items.end(), [](auto& s) { return s.local; });
            if (it == items.end())
                BeginLogin(local);
            else
                BeginLogin(*it, (int)(it - items.begin()));
            break;
        }
        case Symbol::Settings: Change(Screen::Settings); break;
        case Symbol::Quit: Change(Screen::Quit); break;
        default: break;
    }
}

void Arrival::Navigate(int count)
{
    const bool tab = IsKeyPressed(KEY_TAB);
    const bool reverse = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (tab || IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_DOWN))
        selected_ = (selected_ + count + ((tab ? reverse : IsKeyPressed(KEY_UP)) ? -1 : 1)) % count;
}

bool Arrival::Action(const Page& p, int id, float y, const std::string& label, bool primary,
                     Symbol icon)
{
    const auto& c = Ui::CurrentTheme().colors;
    const float h = p.unit * (primary ? 2.45f : 2.f);
    const bool  hover = Ui::MouseOver({ p.left, y - h * .5f, p.width, h });
    const bool  active = hover || selected_ == id;
    const bool  hit = hover && Ui::MousePressed(MOUSE_BUTTON_LEFT);
    if (primary || active)
    {
        DrawRectangleGradientH((int)p.left, (int)(y - h * .5f), (int)p.width, (int)h,
                               Fade(c.accent, active ? .24f : .16f), Fade(c.accent, .07f));
        DrawRectangleRec({ p.left, y - h * .5f, 2, h }, active ? c.instrument : c.accent);
    }
    const bool option = icon == Symbol::Check || icon == Symbol::Uncheck || icon == Symbol::More ||
                        icon == Symbol::Less;
    p.Text(p.left + p.unit * (option ? 1.65f : .8f), y, option ? .92f : .97f, label,
           active || primary ? c.text : c.accent, primary ? Face::Strong : Face::Regular,
           p.width - p.unit * 3);
    p.Icon(icon, option ? p.left + .24f * p.unit : p.left + p.width - 2 * p.unit, y, p.unit * 1.1f,
           c.accent);
    return hit || (selected_ == id && Accept());
}

void Arrival::Servers(const Page& p)
{
    const auto& c = Ui::CurrentTheme().colors;
    const auto& items = recent_.Items();
    const int   count = (int)items.size();
    Navigate(count + 1);
    const float u = p.unit;
    float       y = (p.h - (6 + 2.72f * count) * u) * .5f;
    p.Text(p.left, y, 1.9f, "Servers", c.text, Face::Strong);
    y += 2.9f * u;
    for (int i = 0; i < count; ++i)
    {
        const auto& s = items[i];
        if (Action(p, i, y, s.pilot + "   /   " + s.Address(), false, Symbol::Edit))
        {
            BeginLogin(s, i);
            return;
        }
        y += 2.72f * u;
    }
    if (Action(p, count, y, "Enter address", true))
        BeginLogin({});
}

void Arrival::Field(const Page& p, int id, Rectangle box, const std::string& name,
                    std::string& value, size_t limit, bool mask)
{
    const auto& c = Ui::CurrentTheme().colors;
    if (Ui::MouseOver(box) && Ui::MousePressed(MOUSE_BUTTON_LEFT))
        selected_ = id;
    const bool active =
        selected_ == id && (!Ui::MousePressed(MOUSE_BUTTON_LEFT) || Ui::MouseOver(box));
    if (active)
    {
        auto       keys = Ui::ReadKeys();
        const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ||
                          IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
        const bool pasting = ctrl && IsKeyPressed(KEY_V);
        if (pasting)
        {
            const char* paste = GetClipboardText();
            if (paste)
                keys.chars = paste;
        }
        if (ctrl && IsKeyPressed(KEY_BACKSPACE))
            value.clear();
        // A pasted address replaces the port default as one edit. Reject a lossy
        // edit in full: a truncated or filtered secret could register a different account.
        const bool  password = &value == &login_.secret;
        std::string edited = pasting && !keys.chars.empty() ? std::string() : value;
        const auto  change = Ui::EditText(edited, keys, limit, nullptr, password);
        if (change.rejected)
        {
            error_ = password ? "Use up to 128 Latin or Cyrillic letters, digits and ASCII symbols."
                              : "Use printable ASCII and check the field length.";
            if (password)
                value.clear();
        }
        else if (change.changed)
        {
            value = std::move(edited);
            error_.clear();
            if (pasting && &value == &login_.server.host)
                SplitAddress(login_.server);
        }
    }
    const float u = p.unit;
    p.Text(box.x, box.y - .68f * u, .83f, name, c.accent);
    DrawRectangleRec(box, Fade(c.accent, active ? .14f : .05f));
    DrawRectangleRec({ box.x, box.y + box.height - 1, box.width, active ? 2.f : 1.f },
                     active ? c.accent : c.dim);
    const auto        face = Face::Regular;
    const float       px = roundf(u);
    const std::string shown = mask ? std::string(GetCodepointCount(value.c_str()), '*') : value;
    const float       len = Ui::MeasureString(face, px, shown).x;
    Rectangle         clip{ box.x + .58f * u, box.y, box.width - 1.16f * u, box.height };
    const float       x = clip.x - std::max(0.f, len + 2 - clip.width);
    Ui::DrawString(face, shown, { x, Ui::CentredTop(face, px, box.y, box.height) }, px, c.text,
                   &clip);
    if (active && std::fmod(GetTime(), 1.) < .6)
        DrawRectangleRec({ x + len + 1, box.y + u * .44f, 1.4f, box.height - .88f * u }, c.text);
}

void Arrival::Form(const Page& p)
{
    auto&       s = login_.server;
    const auto& c = Ui::CurrentTheme().colors;
    const int   pilot = s.local ? 0 : 2, secret = pilot + 1, eye = secret + 1, invite = eye + 1;
    const int   remember = invite + (s.local ? 0 : showInvite_ ? 2 : 1);
    const int   submit = remember + (listWritable_ ? 1 : 0);
    const bool  removable = saved_ >= 0 && listWritable_;
    Navigate(submit + 1 + int(removable));
    const float u = std::min(p.unit, p.h / 41.f);
    const float x = p.left, w = p.width;
    const float tall = (s.local ? 19 : 24) + (showInvite_ ? 3.9f : 0) + (removable ? 2.45f : 0);
    float       y = (p.h - tall * u) * .5f + .55f * u;
    p.Text(x, y, 1.85f, s.local ? "Local world" : "Connect", c.text, Face::Strong);
    const std::string brief =
        s.local ? "Only this computer can join. Leaving saves the world and stops its server."
                : "New here? Sign in with an unused name to create a pilot.";
    p.Paragraph(y + 2.18f * u, brief, c.dim);
    y += 5.82f * u;
    if (!s.local)
    {
        Field(p, 0, { x, y, w - 6.7f * u, 2.13f * u }, "Server address (IPv4)", s.host, 21);
        if (selected_ != 0)
            SplitAddress(s);
        Field(p, 1, { x + w - 6 * u, y, 6 * u, 2.13f * u }, "Port", s.port, 5);
        y += 3.95f * u;
    }
    Field(p, pilot, { x, y, w, 2.13f * u }, "Pilot name", s.pilot, 32);
    y += 4 * u;
    Field(p, secret, { x, y, w - 5.7f * u, 2.13f * u }, "Password", login_.secret, 128,
          !showSecret_);
    const Rectangle reveal{ x + w - 5.25f * u, y, 5.25f * u, 2.13f * u };
    const bool      over = Ui::MouseOver(reveal);
    if ((over && Ui::MousePressed(MOUSE_BUTTON_LEFT)) || (selected_ == eye && Accept()))
        showSecret_ = !showSecret_;
    p.Text(reveal.x + .52f * u, y + 1.06f * u, .93f, showSecret_ ? "Hide" : "Show",
           over || selected_ == eye ? c.instrument : c.accent);
    y += 3.95f * u;
    if (!s.local)
    {
        if (Action(p, invite, y, showInvite_ ? "Hide invite code" : "Have an invite code?", false,
                   showInvite_ ? Symbol::Less : Symbol::More))
        {
            showInvite_ = !showInvite_;
            login_.invite.clear();
            selected_ = invite + int(showInvite_);
            return;
        }
        if (showInvite_)
        {
            y += 2.05f * u;
            Field(p, invite + 1, { x, y, w, 2.13f * u }, "Code for first sign-in", login_.invite,
                  64, true);
            y += 1.88f * u;
        }
        y += 2.05f * u;
    }
    if (listWritable_)
    {
        if (Action(p, remember, y, "Remember server and pilot", false,
                   login_.remember ? Symbol::Check : Symbol::Uncheck))
            login_.remember = !login_.remember;
        y += 2.78f * u;
    }
    if (Action(p, submit, y, s.local ? "Start server and join" : "Sign in", true) ||
        (Accept() && (selected_ <= secret || (selected_ == invite + 1 && showInvite_))))
    {
        Submit();
        return;
    }
    if (removable)
    {
        y += 2.54f * u;
        if (Action(p, submit + 1, y, "Remove from list", false, Symbol::Disconnect))
            Change(Screen::Forget);
    }
    if (!error_.empty())
        p.Paragraph(y + 2.2f * u, error_, c.bad);
}

void Arrival::Submit()
{
    SplitAddress(login_.server);
    auto&     s = login_.server;
    const int pilot = s.local ? 0 : 2;
    if (!s.local && !ValidHost(s.host))
    {
        error_ = "Use an IPv4 address such as 192.0.2.14.";
        selected_ = 0;
    }
    else if (!s.local && !ValidPort(s.port))
    {
        error_ = "Enter a port from 1 to 65535.";
        selected_ = 1;
    }
    else if (!s.Valid())
    {
        error_ = "Use 1-32 letters (A-Z), digits, underscores or hyphens.";
        selected_ = pilot;
    }
    else if (login_.secret.empty())
    {
        error_ = "Enter a password for this pilot.";
        selected_ = pilot + 1;
    }
    else
    {
        Change(Screen::Busy);
        showSecret_ = false;
        cancel_ = false;
        stopping_ = false;
        // Never block a frame on TCP, the server startup or the login handshake.
        pending_ =
            std::async(std::launch::async, Connect, std::ref(local_), login_, std::cref(cancel_));
        login_.secret.clear();
        login_.invite.clear();
    }
}

void Arrival::Store()
{
    if (!recent_.Save(file_))
    {
        status_ = "Could not save this server list.";
        listWritable_ = false;
    }
}

void Arrival::Settings(const Page& p)
{
    const auto& c = Ui::CurrentTheme().colors;
    const float u = p.unit, y = p.h * .5f - 6.2f * u;
    p.Text(p.left, y, 1.9f, "Settings", c.text, Face::Strong);
    Navigate(5);
    const auto save = [&]
    {
        if (!settingsWritable_ || !Ui::SaveUiSettings(settingsPath_))
            error_ = "Could not save these settings.";
    };
    const int percent = (int)std::round(100 * Ui::UserScale());
    if (Action(p, 0, y + 3 * u, "Interface scale   " + std::to_string(percent) + "%"))
    {
        Ui::ChooseUserScale(percent >= 200 ? .75f : Ui::UserScale() + .25f);
        save();
    }
    if (Action(p, 1, y + 5.4f * u, "Automatic scale"))
    {
        Ui::UseAutoUserScale(
            Ui::AutoUserScale(GetMonitorHeight(GetCurrentMonitor()), Ui::DisplayScale()));
        save();
    }
    if (Action(p, 2, y + 7.8f * u, "Theme   /   " + Ui::CurrentTheme().name))
    {
        const auto themes = Ui::ListThemes(Ui::ThemeDir());
        const auto it = std::find_if(themes.begin(), themes.end(),
                                     [](auto& t) { return t.id == Ui::ThemeSetting(); });
        if (!themes.empty())
        {
            const std::string id =
                (it == themes.end() || std::next(it) == themes.end() ? themes.front()
                                                                     : *std::next(it))
                    .id;
            nextTheme_ = id;
        }
    }
    if (Action(p, 3, y + 10.2f * u, "Full screen   /   F11"))
        ToggleBorderlessWindowed();
    if (Action(p, 4, y + 13.3f * u, "Done", true))
        Return();
    if (!error_.empty())
        p.Paragraph(y + 16 * u, error_, c.bad);
}

void Arrival::Draw()
{
    const Page  p;
    const auto& c = Ui::CurrentTheme().colors;
    Background(p, texture_);
    if (IsKeyPressed(KEY_F11))
        ToggleBorderlessWindowed();
    if (IsKeyPressed(KEY_ESCAPE))
    {
        Return();
        return;
    }
    if (screen_ == Screen::Home)
    {
        Home();
        return;
    }
    if (screen_ == Screen::Quit || screen_ == Screen::Forget)
    {
        const bool quit = screen_ == Screen::Quit;
        const int  chosen = Menu(
            selected_,
            { { quit ? "Stay in menu" : "Keep server", Symbol::Back },
              { quit ? "Quit game" : "Remove server", quit ? Symbol::Quit : Symbol::Disconnect } },
            quit ? "Quit EconSpace?" : "Remove this entry from the list?",
            quit ? "" : "The pilot will still exist on the server.",
            quit ? Version::NAME : recent_.Items()[saved_].Address());
        if (chosen == 0)
            Return();
        if (chosen == 1)
        {
            if (quit)
                quit_ = true;
            else
            {
                recent_.Forget(saved_);
                Store();
                Change(recent_.Items().empty() ? Screen::Home : Screen::Servers);
            }
        }
        return;
    }
    p.Header(screen_ == Screen::Busy ? "" : Version::NAME, false);
    if (screen_ == Screen::Busy)
    {
        const std::string what = stopping_             ? "Saving world"
                                 : cancel_             ? "Cancelling"
                                 : login_.server.local ? "Starting server"
                                                       : "Connecting";
        p.Text(p.left, p.h * .46f, 1.9f, what, c.text, Face::Strong);
        p.Text(p.left, p.h * .46f + 2.5f * p.unit, .94f, login_.server.Address(), c.dim);
        const float t = .5f + .5f * std::sin((float)GetTime() * 2.2f);
        DrawRectangleRec({ p.left, p.h * .46f + 4.5f * p.unit, p.width, 2 }, c.border);
        DrawRectangleRec(
            { p.left + p.width * .73f * t, p.h * .46f + 4.5f * p.unit, p.width * .27f, 2 },
            c.accent);
        return;
    }
    const Rectangle back{ p.w - p.left - 4.9f * p.unit, p.h * .08f - p.unit, 5 * p.unit,
                          2 * p.unit };
    const bool      hover = Ui::MouseOver(back);
    p.Icon(Symbol::Back, back.x, back.y + p.unit, p.unit, hover ? c.text : c.accent);
    p.Text(back.x + 1.55f * p.unit, back.y + p.unit, .87f, "Back", hover ? c.text : c.accent);
    if (hover && Ui::MousePressed(MOUSE_BUTTON_LEFT))
    {
        Return();
        return;
    }
    if (screen_ == Screen::Servers)
        Servers(p);
    else if (screen_ == Screen::Form)
        Form(p);
    else if (screen_ == Screen::Settings)
        Settings(p);
}

void Arrival::Retry()
{
    Change(Screen::Form, login_.server.local ? 1 : 3);
    if (loginError_.size() > 120 || !ErrorScreen::FindLink(loginError_).empty())
        ErrorScreen::Show({ "Could not join the server", loginError_ });
    else
    {
        if (loginError_.find("invite code") != std::string::npos && !login_.server.local)
            showInvite_ = true;
        error_ = loginError_;
    }
    loginError_.clear();
}

void Arrival::StopLocal()
{
    stopping_ = true;
    Change(Screen::Busy);
    pending_ = std::async(std::launch::async,
                          [this]
                          {
                              local_.Stop();
                              return Result{};
                          });
}

void Arrival::Advance()
{
    // Finish the draw batch before switching fonts or releasing a texture.
    if (!nextTheme_.empty())
    {
        if (Ui::UseTheme(nextTheme_))
        {
            Ui::SetThemeSetting(nextTheme_);
            if (!settingsWritable_ || !Ui::SaveUiSettings(settingsPath_))
                error_ = "Could not save these settings.";
        }
        nextTheme_.clear();
    }
    if (!pending_.valid() || pending_.wait_for(0s) != std::future_status::ready)
        return;
    auto result = pending_.get();
    if (stopping_)
    {
        stopping_ = false;
        quit_ = quitAfterSave_;
        if (!loginError_.empty())
            Retry();
        else
            Change(Screen::Home);
        return;
    }
    const auto& s = login_.server;
    if (cancel_ || !result.connection)
    {
        result.connection.reset();
        if (cancel_ && s.local)
            StopLocal();
        else
        {
            if (!cancel_)
                loginError_ = result.error.empty()
                                  ? "Could not connect. Check the address and port."
                                  : result.error;
            Retry();
        }
        cancel_ = false;
        return;
    }
    // A successful handshake only means we sent an answer. The first non-Bye
    // message is the point at which the server has actually let this pilot in.
    Unload();
    bool retry = false;
    {
        Game game(std::move(result.connection));
        game.SetLocalHost(s.local);
        game.SetPilotName(s.pilot, s.local ? "local" : s.Address());
        game.Run();
        if (game.Joined() && login_.remember)
        {
            recent_.Remember(s);
            saved_ = 0;
            Store();
        }
        retry = game.EndedOnError();
        if (retry && !game.Joined())
        {
            const auto& reason = game.EndReason();
            if (reason.size() <= 120 && ErrorScreen::FindLink(reason).empty())
                loginError_ = reason;
        }
        quit_ = !game.Disconnected() && !retry;
    }
    if (quit_ && !s.local)
        return;
    Load();
    if (s.local)
    {
        quitAfterSave_ = quit_;
        quit_ = false;
        StopLocal();
    }
    else if (retry)
        Retry();
    else
        Change(Screen::Home);
}
}  // namespace

int Run(int argc, char** argv)
{
    int         w = 1280, h = 720;
    std::string shot, open;
    for (int i = 2; i < argc; ++i)
    {
        const std::string key = argv[i];
        if (key == "--size" && i + 2 < argc)
        {
            w = std::clamp(std::atoi(argv[++i]), 960, 7680);
            h = std::clamp(std::atoi(argv[++i]), 600, 4320);
        }
        else if (key == "--shot" && i + 1 < argc)
            shot = argv[++i];
        else if (key == "--open" && i + 1 < argc)
            open = argv[++i];
        else
            return 2;
    }
    if (!Net::Startup())
    {
        ErrorScreen::Show({ "Could not start networking", "The network library did not start." },
                          shot);
        return 1;
    }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | (shot.empty() ? 0u : (unsigned)FLAG_WINDOW_HIDDEN));
    InitWindow(w, h, Version::NAME);
    SetWindowMinSize(960, 600);
    SetTargetFPS(60);
    SetExitKey(KEY_NULL);
    int rc = 0;
    {
        Arrival arrival(!shot.empty());
        arrival.StartAt(open);
        if (!shot.empty())
        {
            RenderTexture2D target = LoadRenderTexture(w, h);
            BeginTextureMode(target);
            arrival.Draw();
            EndTextureMode();
            Image img = LoadImageFromTexture(target.texture);
            ImageFlipVertical(&img);
            if (!ExportImage(img, shot.c_str()))
                rc = 1;
            UnloadImage(img);
            UnloadRenderTexture(target);
        }
        else
        {
            while (!arrival.Done() && !WindowShouldClose())
            {
                BeginDrawing();
                arrival.Draw();
                EndDrawing();
                arrival.Advance();
            }
        }
    }
    CloseWindow();
    Net::Shutdown();
    return rc;
}
}  // namespace Entry
