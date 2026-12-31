// EconSpace — entry point. All logic lives in the Game class.
//   econspace connect <host> <port> <name> <secret> [--zoom Z] [--warp X Y] [--map]
//   [--select] [--menu] [--sensor [RANGE]]
//   [--shot FILE [--frames N]] [--nohud] [--treated] [--perf] [--notreat] [--size W H]
//   [--bench SCENE|all [--warmup N] [--frames N] [--builtlook N]]
//   [--uiscale S] [--open IDS] [--theme ID] [--blur] [--cblind] [--click X Y FRAME]...
//   [--say TEXT FRAME]... [--start ID|random] —
//   connect to an econserver host
//
// Connecting is mandatory: the world lives on an authoritative server and the
// client is a renderer plus an input source. The entry screen and direct connect
// both establish a connection before constructing Game.
#include "core/DataDir.h"
#include "core/Entry.h"
#include "core/UserDir.h"
#include "core/Version.h"
#include "core/ErrorScreen.h"
#include "core/Game.h"
#include "net/Tcp.h"
#include "sim/Auth.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

static int Usage(const char* exe)
{
    std::fprintf(stderr,
                 "EconSpace — run without arguments for the main menu, or connect directly:\n"
                 "  %s connect <host> <port> <name> <secret>\n"
                 "      the secret is this account's; the first login sets it\n"
                 "      --invite CODE\n"
                 "                 the invite code the server's admin sent with your name:\n"
                 "                 needed for the first login only\n"
                 "      --zoom Z   start the camera at zoom Z (1 = a unit is a pixel)\n"
                 "      --warp X Y warp to the point (X, Y) two seconds after joining\n"
                 "      --map      start with the galaxy map open (G/Esc closes it)\n"
                 "      --select   select the nearest thing shortly after joining\n"
                 "      --menu     ...and open its right-click menu\n"
                 "      --mine-field F  select the nearest living field, follow it and mine it\n"
                 "      --select-ship, --lock F, --unlock F, --fire F\n"
                 "                 the nearest ship selected; L, Shift+L and F on frame F\n"
                 "      --dock     fly to the nearest station and dock, shortly after joining\n"
                 "      --market GOOD\n"
                 "                 ...and put its market in front, on GOOD\n"
                 "      --sensor [RANGE]\n"
                 "                 start with the sensor screen open (V/Esc closes it), RANGE\n"
                 "                 world units across\n"
                 "      --shot FILE [--frames N]\n"
                 "                 save frame N (default 60) to FILE as a PNG and exit\n"
                 "      --treated  ...through the screen treatment, as the player sees it\n"
                 "      --nohud    draw the world without the HUD\n"
                 "      --bench S  a fixed scene (see docs/performance.md) or all, as JSON\n"
                 "                 (--warmup N, --frames N, --builtlook 0-4; --start random)\n"
                 "      --perf     run N frames (--frames, default 60) uncapped and print\n"
                 "                 what they cost, CPU and GPU per phase, to stderr; F9\n"
                 "                 shows the same in game\n"
                 "      --notreat  start with the screen treatment off (look.json untouched)\n"
                 "      --size W H open the window at W x H\n"
                 "      --uiscale S\n"
                 "                 the interface at scale S, whatever the display asks for\n"
                 "      --open IDS start with these windows open, e.g. radar,missions,settings\n"
                 "      --theme ID the interface in data/ui_themes/ID.json for this run\n"
                 "      --blur     blur the world behind the windows, in a theme that offers it\n"
                 "      --cblind   the colour-blind standing palette, orange and blue\n"
                 "      --start ID|random\n"
                 "                 a new pilot begins at this start (a system id) or any,\n"
                 "                 without being shown the choice\n"
                 "      --click X Y FRAME\n"
                 "                 a left click at (X, Y) on frame FRAME; repeatable\n"
                 "      --right-click X Y FRAME\n"
                 "                 the same with the right button: a star's menu on the map\n"
                 "      --scan FRAME\n"
                 "                 a pass of the ship's scanner on frame FRAME; repeatable\n"
                 "      --flash TEXT FRAME\n"
                 "                 show TEXT as the centre flash on frame FRAME; repeatable\n"
                 "      --keeplayout\n"
                 "                 read and write ui_layout.json in a scripted run\n"
                 "      --say TEXT FRAME\n"
                 "                 send TEXT to chat on frame FRAME, as typed (/w pilot ...\n"
                 "                 whispers); repeatable\n"
                 "\n"
                 "Start a server first:\n"
                 "  econserver host 50800\n",
                 exe);
    return 2;
}

int main(int argc, char** argv)
{
    UserDir::DesktopLog("econspace");
    // Before data/ is looked for: a version is asked of a binary that may be anywhere (#400).
    if (argc >= 2 && std::strcmp(argv[1], "--version") == 0)
    {
        std::printf("%s (%s)\n", Version::NAME, Version::NUMBER);
        return 0;
    }
    // data/ is found at runtime -- beside the exe in a copied build (#399). Before the
    // arguments are read: --data is taken out of them.
    if (DataDir::Resolve(argc, argv, "econspace").empty())
        return 1;
    if (argc == 1 || std::strcmp(argv[1], "--menu") == 0)
        return Entry::Run(argc, argv);
    if (argc < 6 || std::strcmp(argv[1], "connect") != 0)
        return Usage(argv[0]);

    const std::string    host = argv[2];
    const unsigned short port = (unsigned short)std::atoi(argv[3]);
    // Who this is, and what proves it (#3, #106). The secret itself is never sent: the
    // server challenges, and the client answers with something good for one connection.
    const std::string account = argv[4];
    const std::string secret = argv[5];
    float             startZoom = 0.0f;  // 0: the default
    bool              warp = false;
    bool              map = false;
    bool              select = false, menu = false, selectShip = false;
    bool              dock = false;
    bool              fit = false;  // --fit: the hangar open on its Fit tab (#279)
    std::string       market;       // --market GOOD: the market in front, on that good (#343)
    bool              sensor = false;
    float             sensorRange = 0.0f;  // 0: the default
    Vector2           warpTo = { 0.0f, 0.0f };
    std::string       shot;
    int               frames = 60;
    bool              nohud = false;
    bool              perf = false;
    double            reportAfter = -1.0;  // --report-after SECONDS
    std::string       bench;               // --bench SCENE|all (#363)
    int               benchWarm = 120, benchLook = -1;
    bool              notreat = false;
    bool              treated = false;
    int               width = 0, height = 0;
    std::string       theme;  // --theme: for this run only
    bool              blur = false;
    bool              cblind = false;
    struct Click
    {
        float x, y;
        int   frame;
        int   button;
    };
    std::vector<Click> clicks;  // --click X Y FRAME, any number of them
    struct Say
    {
        std::string text;
        int         frame;
    };
    std::vector<Say> says;                          // --say TEXT FRAME (#347)
    std::vector<Say> flashes;                       // --flash TEXT FRAME (#649)
    std::vector<int> scans;                         // --scan FRAME (#346)
    std::vector<int> mineFieldsAt, selectFieldsAt;  // --mine-field FRAME (#617)
    std::vector<int> locksAt, unlocksAt, firesAt;   // --lock, --unlock, --fire FRAME (#619)
    struct DragArg
    {
        Vector2 from, to;
        int     frame, release;
    };
    std::vector<DragArg> drags;               // --drag X1 Y1 X2 Y2 FRAME RELEASE (#472)
    float                uiScale = 0.0f;      // 0: the player's setting times the display's
    bool                 keepLayout = false;  // --keeplayout: ui_layout.json in a scripted run
    std::string          openWindows;         // --open radar,missions,settings
    std::string          startAt;             // --start ID|random (#342 S2)
    std::string          invite;  // --invite CODE: the first login on a server with a list
    for (int i = 6; i < argc; i++)
        if (std::strcmp(argv[i], "--zoom") == 0 && i + 1 < argc)
            startZoom = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--shapes") == 0)
        {
            // accepted and ignored: shapes are the only look now (#123)
        }
        else if (std::strcmp(argv[i], "--map") == 0)
            map = true;
        else if (std::strcmp(argv[i], "--select") == 0)
            select = true;
        else if (std::strcmp(argv[i], "--menu") == 0)
            select = menu = true;
        else if (std::strcmp(argv[i], "--select-ship") == 0)
            select = selectShip = true;
        else if (std::strcmp(argv[i], "--dock") == 0)
            dock = true;
        else if (std::strcmp(argv[i], "--fit") == 0)
            fit = true;
        else if (std::strcmp(argv[i], "--market") == 0 && i + 1 < argc)
            market = argv[++i];
        else if (std::strcmp(argv[i], "--sensor") == 0)
        {
            sensor = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
                sensorRange = (float)std::atof(argv[++i]);
        }
        else if (std::strcmp(argv[i], "--shot") == 0 && i + 1 < argc)
            shot = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            frames = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--nohud") == 0)
            nohud = true;
        else if (std::strcmp(argv[i], "--perf") == 0)
            perf = true;
        else if (std::strcmp(argv[i], "--report-after") == 0 && i + 1 < argc)
            reportAfter = std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--bench") == 0 && i + 1 < argc)
            bench = argv[++i];
        else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc)
            benchWarm = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--builtlook") == 0 && i + 1 < argc)
            benchLook = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--notreat") == 0)
            notreat = true;
        else if (std::strcmp(argv[i], "--treated") == 0)
            treated = true;
        else if (std::strcmp(argv[i], "--size") == 0 && i + 2 < argc)
        {
            width = std::atoi(argv[i + 1]);
            height = std::atoi(argv[i + 2]);
            i += 2;
        }
        else if (std::strcmp(argv[i], "--uiscale") == 0 && i + 1 < argc)
            uiScale = (float)std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--open") == 0 && i + 1 < argc)
            openWindows = argv[++i];
        else if (std::strcmp(argv[i], "--theme") == 0 && i + 1 < argc)
            theme = argv[++i];
        else if (std::strcmp(argv[i], "--keeplayout") == 0)
            keepLayout = true;
        else if (std::strcmp(argv[i], "--blur") == 0)
            blur = true;
        else if (std::strcmp(argv[i], "--cblind") == 0)
            cblind = true;
        else if (std::strcmp(argv[i], "--start") == 0 && i + 1 < argc)
            startAt = argv[++i];
        else if (std::strcmp(argv[i], "--invite") == 0 && i + 1 < argc)
            invite = argv[++i];
        else if ((std::strcmp(argv[i], "--click") == 0 ||
                  std::strcmp(argv[i], "--right-click") == 0) &&
                 i + 3 < argc)
        {
            const int button =
                argv[i][2] == 'r' ? MOUSE_BUTTON_RIGHT : MOUSE_BUTTON_LEFT;  // --right-click
            clicks.push_back({ (float)std::atof(argv[i + 1]), (float)std::atof(argv[i + 2]),
                               std::atoi(argv[i + 3]), button });
            i += 3;
        }
        else if (std::strcmp(argv[i], "--drag") == 0 && i + 6 < argc)
        {
            drags.push_back({ { (float)std::atof(argv[i + 1]), (float)std::atof(argv[i + 2]) },
                              { (float)std::atof(argv[i + 3]), (float)std::atof(argv[i + 4]) },
                              std::atoi(argv[i + 5]),
                              std::atoi(argv[i + 6]) });
            i += 6;
        }
        else if (std::strcmp(argv[i], "--scan") == 0 && i + 1 < argc)
            scans.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--lock") == 0 && i + 1 < argc)
            locksAt.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--unlock") == 0 && i + 1 < argc)
            unlocksAt.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--fire") == 0 && i + 1 < argc)
            firesAt.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--select-field") == 0 && i + 1 < argc)
            selectFieldsAt.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--mine-field") == 0 && i + 1 < argc)
            mineFieldsAt.push_back(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--flash") == 0 && i + 2 < argc)
        {
            flashes.push_back({ argv[i + 1], std::atoi(argv[i + 2]) });
            i += 2;
        }
        else if (std::strcmp(argv[i], "--say") == 0 && i + 2 < argc)
        {
            says.push_back({ argv[i + 1], std::atoi(argv[i + 2]) });
            i += 2;
        }
        else if (std::strcmp(argv[i], "--warp") == 0 && i + 2 < argc)
        {
            warpTo = { (float)std::atof(argv[i + 1]), (float)std::atof(argv[i + 2]) };
            warp = true;
            i += 2;
        }

    if (!Net::Startup())
    {
        ErrorScreen::Show({ "Could not start networking",
                            "The system's network library (winsock) did not start." },
                          shot);
        return 1;
    }

    // Every way of not getting in is shown in a window that stays until the player closes it
    // (#400): started from a shortcut, a line on stderr is a window that flashes and vanishes.
    std::string                         dialError;
    std::unique_ptr<Net::TcpConnection> conn = Net::Dial(host, port, 10.0, &dialError);
    if (!conn)
    {
        // No fallback: there is no offline mode to fall back to.
        ErrorScreen::Show({ "Could not connect",
                            "Tried " + host + ":" + std::to_string(port) + ": " + dialError +
                                ".\n\nCheck the address and the port, that econserver is "
                                "running there, and -- for a server on another machine -- that "
                                "it was started with --public and its firewall lets the port "
                                "through." },
                          shot);
        Net::Shutdown();
        return 1;
    }

    // Log in before anything else. Until this completes the server has a socket with
    // nobody behind it, and it drops one that stays silent.
    {
        std::string why;
        if (!Auth::ClientHandshake(*conn, account, secret, 10.0, why, invite))
        {
            conn.reset();
            ErrorScreen::Show({ "Could not join the server", "Logging in to " + host + ":" +
                                                                 std::to_string(port) + " as " +
                                                                 account + ": " + why },
                              shot);
            Net::Shutdown();
            return 1;
        }
    }

    bool failed = false;
    bool menuAfterPlay = false;
    {
        // A shot comes from a render texture; a hidden window keeps a scripted run from
        // stealing focus from whoever is using the machine (#293).
        if (!shot.empty() || perf || !bench.empty())
            SetConfigFlags(FLAG_WINDOW_HIDDEN);
        Game game(std::move(conn));
        if (width > 0 && height > 0)
            game.SetResolution(width, height);
        else if (!bench.empty())
            game.SetResolution(1920, 1080);  // the target's resolution (#363)
        if ((!shot.empty() || perf || !bench.empty()) && !keepLayout)
            game.UseNoLayoutFile();  // a script neither sees nor moves the player's windows
        game.SetPilotName(account, host + ":" + std::to_string(port));
        if (uiScale > 0.0f)
            game.SetUiScale(uiScale);
        if (startZoom > 0.0f)
            game.SetStartZoom(startZoom);
        if (warp)
            game.StartWithWarp(warpTo);
        if (map)
            game.StartOnMap();
        if (select)
            game.StartWithSelection(menu, selectShip);
        if (dock)
            game.StartDocking();
        if (sensor)
            game.StartOnSensor(sensorRange);
        if (!openWindows.empty())
            game.StartWithWindows(openWindows);
        if (!theme.empty())
            game.SetThemeForRun(theme);
        if (blur)
            game.SetBlurForRun(true);
        if (cblind)
            game.SetColourBlindForRun(true);
        if (!startAt.empty())
            game.AnswerStartWith(startAt);
        for (const Click& c : clicks)
            game.AddScriptedClick(c.x, c.y, c.frame, c.button);
        for (const Say& s : says)
            game.AddScriptedSay(s.text, s.frame);
        for (const Say& s : flashes)
            game.AddScriptedFlash(s.text, s.frame);
        for (const DragArg& d : drags)
            game.AddScriptedDrag(d.from, d.to, d.frame, d.release);
        for (int f : scans)
            game.AddScriptedScan(f);
        for (int f : locksAt)
            game.AddScriptedLock(f);
        for (int f : unlocksAt)
            game.AddScriptedUnlock(f);
        for (int f : firesAt)
            game.AddScriptedFire(f);
        for (int f : mineFieldsAt)
            game.AddScriptedMineField(f);
        for (int f : selectFieldsAt)
            game.AddScriptedSelectField(f);
        if (fit)
            game.StartOnFit();
        if (!market.empty())
            game.StartOnMarket(market);
        if (!shot.empty())
            game.TakeShot(shot, frames, treated);
        if (nohud)
            game.HideHud();
        if (notreat)
            game.DisableTreatment();
        if (perf)
            game.MeasurePerf(frames);
        if (reportAfter >= 0.0)
            game.SetFirstReportAfter(reportAfter);
        if (!bench.empty())
            game.StartBench(bench, benchWarm, frames == 60 ? 300 : frames, benchLook);
        game.Run();
        failed = game.EndedOnError();
        menuAfterPlay = game.Disconnected() && shot.empty() && !perf && bench.empty();
    }  // the socket closes with Game, before winsock is unloaded

    Net::Shutdown();
    if (menuAfterPlay)
        return Entry::Run(1, argv);
    return failed ? 1 : 0;  // non-zero keeps a .bat's console open on the reason (#400)
}
