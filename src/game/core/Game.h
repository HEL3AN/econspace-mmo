#pragma once

#include "raylib.h"
#include "entities/Entity.h"
#include "entities/Ship.h"
#include "missions/MissionSystem.h"
#include "core/Gunnery.h"
#include "core/WorldLoader.h"
#include "sim/PlayerStep.h"
#include "sim/Protocol.h"
#include "net/Transport.h"
#include "net/Tcp.h"
#include "render/GlyphBackend.h"  // ShapeBackend
#include "render/MaterialLibrary.h"
#include "render/CameraRig.h"
#include "sim/Overview.h"
#include "sim/Sensor.h"
#include "sim/WorldClock.h"
#include "render/Backdrop.h"
#include "render/Treatment.h"
#include "render/TreatmentPanel.h"
#include "player/Player.h"
#include <string>
#include "ui/ContextMenu.h"
#include "ui/Desk.h"
#include "ui/Drag.h"
#include "ui/Layout.h"
#include "ui/UiTheme.h"  // UseTheme, for --theme
#include "core/Actions.h"
#include "core/Interpolation.h"
#include "core/Prediction.h"
#include "core/Faction.h"
#include "core/Paint.h"
#include "core/Goal.h"
#include "core/Navigation.h"
#include "core/ChatDraft.h"
#include "core/KeyBindings.h"
#include <set>
#include "core/CorpMembership.h"
#include "economy/Resource.h"
#include <algorithm>
#include <deque>
#include <map>
#include <vector>
#include <memory>

class Station;  // used only as pointers
class AsteroidField;
class NpcShip;
enum class NpcRole;  // NPC role (defined in entities/NpcShip.h)

// Game mode: flying in space, or the docked-station screen.
enum class GameMode
{
    Flying,
    Docked
};

// A weapon beam for the current frame (for rendering).
struct Beam
{
    Vector2 a;
    Vector2 b;
    Color   color;
    float   quality = 1.0f;  // how well the shot hit (#619 slice 2): the beam is drawn by it
};

// The moment an omen lands (#617 slice 3): a soft disc that swells and fades where it did, over
// a couple of seconds. The client's own, started by the delta that swaps the omen's look for the
// debris; nothing about it is sent, and a pilot who arrives later sees the field and no flash.
struct Flash
{
    Vector2 pos;
    float   size = 0.0f;  // the field's, in world units
    double  startedAt = 0.0;
};

// A background star for the parallax sky: base position within the tile,
// depth (fraction of camera shift), and brightness.
struct BgStar
{
    Vector2       base;
    float         depth;
    unsigned char shade;
};

// Owns the game state and runs the main loop.
// RAII: the constructor opens the window, the destructor closes it.
class Game
{
public:
    // The client's fixed step: prediction and input numbering both run on it, and it must
    // match the server's SIM_DT or one input stops meaning one tick -- so it is not a
    // second copy of the number, it is the same one.
    static constexpr float SIM_DT = Sim::SIM_DT;

    // Takes an already-established connection to an econserver host (main() dials it).
    // There is no offline mode: without a connection there is no world to render.
    explicit Game(std::unique_ptr<Net::TcpConnection> conn);

    // Where the camera starts (--zoom): for looking at a scale without a wheel, which is
    // also how a screenshot of one is taken -- synthetic input does not reach the window.
    void SetStartZoom(float zoom) { rig_.SetZoom(zoom); }
    // Order a warp to a point shortly after joining (--warp X Y): for watching a warp, and
    // screenshotting one, without a hand on the controls.
    void StartWithWarp(Vector2 target)
    {
        startWarpTarget_ = target;
        startWarpFrames_ = 120;  // two seconds: the first snapshots have placed the ship
    }
    // Select the nearest thing shortly after joining, and with `menu` open its right-click
    // menu too (--select, --menu): for a picture of the selected-item window and the
    // actions, without a hand on the mouse.
    // `ships` (--select-ship): the nearest ship, hostile first -- what Tab picks (#619).
    void StartWithSelection(bool menu, bool ships = false)
    {
        startSelectFrames_ = 90;
        startMenu_ = menu;
        startSelectShips_ = ships;
    }
    // Fly to the nearest station and dock shortly after joining (--dock): for a picture of the
    // station's windows without a hand on the controls.
    void StartDocking() { startDockFrames_ = 90; }
    // --start ID|random: if the server asks where to begin (#342 S2), answer this without
    // showing the choice -- a script cannot click.
    void AnswerStartWith(const std::string& id) { autoStart_ = id; }
    // Start with the galaxy map open (--map): for seeing the index the server sent without
    // a hand on the keyboard.
    void StartOnMap() { desk_.SetOpen(WIN_MAP, true); }
    // Start with the hangar open on its Fit tab (--fit): a picture of the tab needs it. The
    // hangar is a tab of the docked stack, so it is brought to the front once docked (Run).
    void StartOnFit()
    {
        desk_.SetOpen(WIN_HANGAR, true);
        hangarTab_ = 1;
        fitForward_ = true;
    }
    // Start with the market in front once docked, on the good named (--market GOOD, #343): a
    // picture of buying needs it.
    void StartOnMarket(const std::string& good)
    {
        ResourceType g;
        if (Goods::Find(good, g))
            marketSel_ = g.Index();
        marketForward_ = true;
    }
    // The interface at exactly this scale, whatever the display asks for (--uiscale): for
    // pictures that look the same on every machine. Not saved.
    void SetUiScale(float s)
    {
        Ui::SetUserScale(s);
        Ui::OverrideDisplayScale(1.0f);
        uiScaleLocked_ = true;
    }
    // Start with the sensor screen open (--sensor), at a range if one is given: the same
    // reason as --map, for a picture of the instrument.
    void StartOnSensor(float range)
    {
        desk_.SetOpen(WIN_SENSOR, true);
        if (range > 0.0f)
            sensorRange_ = Sensor::StepRange(range, 0);
    }
    // Start with these windows open (--open radar,missions): a picture of a window needs it
    // open, and synthetic clicks do not reach a hidden window. Ids as the desk knows them.
    void StartWithWindows(const std::string& ids)
    {
        size_t from = 0;
        while (from <= ids.size())
        {
            const size_t comma = std::min(ids.find(',', from), ids.size());
            if (comma > from)
                desk_.SetOpen(ids.substr(from, comma - from), true);
            from = comma + 1;
        }
    }
    // Save the frame drawn after N frames to a PNG and exit (--shot FILE --frames N): the
    // editor's mechanism, for pictures of the game itself. The frame is drawn into a
    // texture of its own, because with the screen off the window's pixels read back blank,
    // and without the screen treatment, which keeps a target of its own.
    // `treated` (--treated) puts the shot through the screen treatment, as the player sees it.
    void TakeShot(const std::string& path, int frames, bool treated = false)
    {
        shotPath_ = path;
        shotFrames_ = frames;
        shotTreated_ = treated;
    }
    // Draw the world alone, without the HUD (--nohud): for a picture of the place rather
    // than of the instruments. Nothing else changes; the windows still exist.
    void HideHud() { hudHidden_ = true; }
    // Measure what frames cost (--perf, #296): uncapped, the GPU waited for at every phase,
    // and the averages over the second half of `frames` printed to stderr before exiting --
    // the first half is the connection settling. With --shot the shot frame ends the run.
    void MeasurePerf(int frames);
    // The bench (--bench SCENE|all, #363, core/GameBench.h): a fixed scene stands in for the
    // world, the camera and the clock are frozen, and per-phase CPU and GPU times for
    // `frames` frames after `warm` of warming up are printed as one line of JSON per scene.
    void StartBench(const std::string& scene, int warm, int frames, int builtLook);
    // Start the screen treatment off (--notreat) without touching look.json: for measuring
    // what the passes cost.
    void DisableTreatment() { treatment_.Config().enabled = false; }
    // Open at a given size (--size W H): a measurement at the resolution of the machine it
    // is about, rather than at the default window's.
    void SetResolution(int w, int h) { ApplyResolution(w, h); }
    // This theme for one run (--theme ID), whatever ui_settings.json says: a picture of each
    // theme without touching the file. Not saved.
    void SetThemeForRun(const std::string& id) { Ui::UseTheme(id); }
    // "Blur behind windows" on for one run (--blur). Not saved unless Settings saves.
    void SetBlurForRun(bool on) { Ui::SetBlurSetting(on); }
    // The colour-blind standing palette (--cblind), for a picture of it.
    void SetColourBlindForRun(bool on) { Ui::SetColourBlindSetting(on); }
    // A click at (x, y) on frame `frame` (--click X Y FRAME, --right-click for the right
    // button), played into raylib's own input state: the desk, the layouts and the widgets see
    // it exactly as they see the mouse, which a click sent to the window from outside never
    // reaches (a hidden window has no focus to give it). For checking, in a real client, what
    // a click does.
    void AddScriptedClick(float x, float y, int frame, int button = MOUSE_BUTTON_LEFT)
    {
        clicks_.push_back({ x, y, frame, button });
    }
    // A drag (--drag X1 Y1 X2 Y2 FRAME RELEASE, #472): pressed at the first point on `frame`,
    // pulled to the second over the next frames and let go on `release` -- or held, with 0, so
    // a screenshot shows the drag under way. Played into raylib's input as a click is.
    void AddScriptedDrag(Vector2 from, Vector2 to, int frame, int release)
    {
        drags_.push_back({ from, to, frame, release });
    }
    // A chat line sent on frame `frame` (--say TEXT FRAME), as if typed into the chat window:
    // two clients and a server show what local chat does without a hand on either (#347).
    void AddScriptedSay(const std::string& text, int frame) { says_.push_back({ text, frame }); }
    // --flash TEXT FRAME: the centre flash shown on that frame, as a journal event shows it (#649).
    void AddScriptedFlash(const std::string& text, int frame)
    {
        flashesAt_.push_back({ text, frame });
    }
    // --scan FRAME: a pass of the scanner asked for on that frame (#346).
    void AddScriptedScan(int frame) { scans_.push_back(frame); }
    // --lock FRAME, --unlock FRAME, --fire FRAME: what L, Shift+L and F do, on that frame (#619).
    void AddScriptedLock(int frame) { locksAt_.push_back(frame); }
    void AddScriptedUnlock(int frame) { unlocksAt_.push_back(frame); }
    void AddScriptedFire(int frame) { firesAt_.push_back(frame); }
    // --mine-field F: on frame F select the nearest field with a life, follow it at a short range
    // (it moves: a comet) and start the mining laser -- the keys a pilot would press (#617).
    void AddScriptedMineField(int frame) { mineFieldsAt_.push_back(frame); }
    // --select-field F: only the selecting (an omen too).
    void AddScriptedSelectField(int frame) { selectFieldsAt_.push_back(frame); }
    // Who this client is logged in as, and on which server: a discoverer may name what they
    // found (#145), and the window layout (#297, #427) and the map's itinerary (#432) are
    // kept per server and pilot.
    void SetPilotName(const std::string& n, const std::string& server = std::string());
    // A scripted run (--shot, --perf) shows the default layout and leaves the player's alone
    // (#427): a screenshot is of the windows as a new pilot finds them, and a script that
    // opened the missions must not find them open again in the next game. Before
    // SetPilotName.
    void UseNoLayoutFile() { layoutFile_ = false; }
    ~Game();

    // Until the pilot leaves, the window closes, or the connection ends (#400).
    void Run();
    void SetLocalHost(bool local) { localHost_ = local; }
    bool Disconnected() const { return exit_ == Exit::Disconnect; }
    // Whether Run ended on such a failure rather than the player closing the window.
    bool               EndedOnError() const { return !endReason_.empty(); }
    bool               Joined() const { return heardFromServer_; }
    const std::string& EndReason() const { return endReason_; }

private:
    void HandlePlayInput(float dt);
    void HandleInput(float dt, bool typing);  // client: input → player command (cmd_)
    void HandleDockedInput(bool typing);      // docked: the menu bar and the keys that open windows
    void DrawWorld();
    void DrawStarfield();  // parallax star background (screen coordinates)
    void DrawHud();
    Rectangle FreeHudSpot(Rectangle want, bool avoidTopBand, bool* fits = nullptr) const;
    void      DrawCentreColumn(bool flying, bool dockHintShown);  // dock, hold and flash (#660)
    // Docked (#297): the station's hall where the world would be, and its windows on the desk
    // -- the station itself, its market and its hangar -- with the missions window beside
    // them. GameStation.cpp.
    bool DrawStationHall();                       // true if a berth was presented to the renderer
    void DrawStationContent(const Ui::Frame& f);  // who runs it, the account, undock
    void DrawMarketContent(const Ui::Frame& f);   // what it pays for what is in the hold
    void DrawHangarContent(const Ui::Frame& f);   // the hulls: fly, switch, buy
    void DrawLossContent(const Ui::Frame& f);     // a ship was lost: what, and what paid (#344)
    void DrawPaintPainter(Ui::Layout& L);         // a pilot's own paint on a livery (#552)
    void DrawModuleBar(Ui::Layout& L);            // the status window's module slots (#619 slice 3)
    void DrawFitTab(Ui::Layout& L, bool wide);    // ...and the Fit tab: refit (#279)
    // Orders to the server (#343); `where` is the container sold from or bought into, empty for
    // the hold (#472).
    void SellCargo(ResourceType type, int amount, const std::string& where = std::string());
    void BuyCargo(ResourceType type, int amount, const std::string& where = std::string());
    // A sale from the market window (#650): goes straight out when it takes only free units,
    // otherwise waits in `pendingSell_` for one more click on the units a mission needs.
    void    RequestSell(ResourceType type, int amount, const std::string& where = std::string());
    RepTier DockedTier() const;  // what the docked station's owner thinks of this pilot
    // Docked at a player's structure rather than a station (#433, #438): it, found by the
    // snapshot's id each time it is asked -- never kept -- or null.
    const Entity* DockedStructure() const;
    // The inventory window (#472, GameInventory.cpp): the containers reachable here -- the hold,
    // and a structure's storage when it is this pilot's side's (#438) -- what each holds, and
    // moves between them by button or by dragging a row onto another container.
    void DrawInventoryContent(const Ui::Frame& f);
    // An order to the server to move goods between two containers here, by their
    // InventoryList ids; a refusal comes back in the journal.
    void RequestMove(const std::string& from, const std::string& to, ResourceType type, int amount);
    // A good dragged from the inventory onto the market (#472): chosen there, with the amount
    // dragged ready to sell. Selling stays a click.
    void TakeMarketDrop(Ui::Layout& L);
    // The draft fit puts `by` more (or fewer) of `module` on a socket group (#472 slice 10); what
    // the Fit tab's + and - buttons and a module dragged off a socket into the inventory all go
    // through, so there is one path and Apply is the only verb sent.
    void ChangeFitDraft(const std::string& in, const std::string& on, const std::string& module,
                        int by);
    // ...and onto the world in space: jettisoned into a can (#472).
    void TakeWorldDrop();
    // The hangar's rent at a station (#472): free and rented units, and the field to change it.
    void DrawHangarRent(Ui::Layout& L);

    void SetupWindows();   // puts every window, screen and popup on the desk
    void HandleMenuBar();  // menu bar input: a button toggles its window
    bool CompactMenu() const;
    void DrawQuick();
    void DrawMenuBar(const char* owner);
    // The system and its security, top centre, under the windows; the goal under it.
    void DrawLocation(const Goal::Prompt& goal, bool hintPass);
    // What to do next (#364): one line under the location plate, from the player's state
    // (Goal::Next), and a pointer at what it names -- the station in space, the missions
    // window docked. Empty while it is turned off or the loop has been learned.
    Goal::Prompt CurrentGoal() const;
    void         DrawGoalPointer(const Goal::Prompt& goal);
    // The instruments laid over the world view (#361): a marker on the player's own ship
    // and a standing bracket on every other ship in view. Drawn in screen space, under the
    // windows -- an instrument, so its colour is standing and never the object's (#117).
    void  DrawSpaceBrackets();
    float ShipBracketRadius(const Entity& ship) const;
    // Targeting (#619): looking is free, a lock is a commitment, and the guns fire at the active
    // lock. These send the verbs; the server decides and the snapshot says what came of them.
    void                         LockSelected();
    void                         UnlockSelected();      // the selection's lock, else the active one
    void                         CycleTarget(int dir);  // select the next ship, hostile first
    void                         ShowSelection();
    const Proto::EntitySnapshot* SelectedContact() const;
    const Proto::LockView*       MyLock(int id) const;
    const Proto::LockedByView*   LockingMe(int id) const;
    void                         ApplyResolution(int w, int h);  // changes the window size
    void                         DrawSettingsContent(const Ui::Frame&);
    void                         DrawDisplaySettings(const Ui::Frame&, Ui::Layout&);
    void                         DrawInterfaceSettings(const Ui::Frame&, Ui::Layout&);
    void                         DrawPilotSettings(Ui::Layout&);
    bool                         SaveSettings() const;
    void                         DrawKeySettings(Ui::Layout&);
    void                         DrawKeyPrompt(Ui::Layout&);
    bool EditingKey() const { return bindingEdit_ != KEY_NULL || restoreKeys_; }
    void CancelKeyEdit();
    bool HandleKeyEdit();
    void ApplyBindings(const Controls::KeyBindings& next);
    void OpenContextMenu(Entity* target);  // right-click action menu on an object, at the cursor
    void OpenContextMenu(Entity* target, Vector2 at);
    void OpenContextMenuAt(Vector2 worldPoint);  // right-click menu on empty space
    // What the client knows about a thing, for Actions::For; and doing one of its actions.
    // The target is looked up by id when the action runs: a menu outlives a frame, and the
    // proxy it was opened on may not.
    Actions::Target ActionTarget(const Entity& e) const;
    void            Perform(const Actions::Action& a, int targetId, Vector2 point);
    // Navigation orders (client → command; applied by the server in StepPlayerShip).
    void        OrderAutopilot(Vector2 target, float stopDist);  // fly to a point
    void        OrderWarp(Vector2 target, float dropDist);       // warp to a point
    std::string ModuleHint(const Proto::ModuleView& m, int slot) const;
    void        DrawShipGauges(Ui::Layout& layout);
    void        DrawFlightContent(const Ui::Frame& f);
    bool        DrawAimHint(bool paint) const;
    void        DrawStatusContent(const Ui::Frame& f);  // contents of the status window
    std::string Manoeuvre() const;
    bool        BusyFlying(int dockingAt = 0) const;
    void        SetWeapons(bool on);
    void        DrawTargetContent(const Ui::Frame& f);  // the selected item: what it is, what to do
    // ...and, for one's own armed structure, its rules of engagement and what they cost (#340)
    void DrawDefenceControls(Ui::Layout& L, const Proto::EntityLayout& el);
    void DrawOverviewContent(const Ui::Frame& f);  // list of objects in the system
    void DrawRadarContent(const Ui::Frame& f);     // system radar minimap
    void DrawMissionsContent(const Ui::Frame& f);  // missions taken and offered, and one in full
    // Chat (#347), in GameChat.cpp: the log, the line being typed and who is in local.
    void DrawChatContent(const Ui::Frame& f);
    void DrawChatHistory(Ui::Layout& layout, const std::string& me);
    void DrawChatPilots(Ui::Layout& layout, const std::string& me, float width);
    // The scanner (#346), in GameScan.cpp: a pass, and the signatures it has found.
    void DrawScannerContent(const Ui::Frame& f);
    // The Trade window (#473), in GameTrade.cpp.
    void DrawTradeContent(const Ui::Frame& f);
    // The Contracts window (#473), in GameBoard.cpp.
    void DrawBoardContent(const Ui::Frame& f);
    void DrawContractList(const Ui::Frame& f);
    void DrawContractForm();
    void SendBoard(const Proto::Act::Board& b);
    void SendDeal(const std::string& action, const std::string& with = std::string(),
                  const Exchange::Bundle& bundle = Exchange::Bundle(), int rev = 0);
    // Corporations (#347), in GameCorp.cpp: the window, a verb sent, and what the client knows
    // of who is in which.
    void DrawCorpContent(const Ui::Frame& f);
    void ReceiveCorpView(Proto::CorpView view);
    void ResetCorpFields();
    void DrawCorpInvites(Ui::Layout& L, const std::string& me, std::vector<Proto::CorpAct>& acts);
    void DrawCorpMembers(Ui::Layout& L, const std::string& me, float width,
                         std::vector<Proto::CorpAct>& acts);
    void DrawCorpPolicy(Ui::Layout& L, bool leads, std::vector<Proto::CorpAct>& acts);
    static std::string PilotLabel(const std::string& name, float room);
    void               SendCorpAct(const Proto::CorpAct& act);
    void               SendAction(const Proto::Action& act);  // a one-shot verb, sent now (#354)
    // What building in this system takes (#431 slice 6), and the button that buys or renews
    // the licence: in the station window and the corporation window alike.
    void DrawLicenceOffer(Ui::Layout& L);  // a station's: bought where it is granted (#509)
    void DrawOfficesHeld(Ui::Layout& L);   // the corporation window's offices (#572)
    void DrawLicencesHeld(Ui::Layout& L, bool mayPay);  // the corporation window's
    void DrawTreasuryTab(Ui::Layout& L, bool leads, std::vector<Proto::CorpAct>& acts);
    // Handing the docked structure over (#468): to a pilot or a corporation's [TICKER], for its
    // owner -- or its corporation's CEO or a director. Nothing for anyone else.
    void DrawTransfer(Ui::Layout& L, const Entity& structure);
    bool CorpCommand(const std::string& rest);  // "/corp <verb> ...", as typed in chat
    // A pilot's ticker, as far as this client knows: its own corporation's members, and the
    // pilots in local. Empty for none, or not known.
    std::string TickerOf(const std::string& pilot) const;
    // "[TICK] pilot", or the name alone for a pilot in no corporation.
    std::string Tagged(const std::string& pilot) const;
    bool        InMyCorp(const std::string& pilot) const;  // never this pilot
    // Whether this pilot manages `owner`'s structures: theirs, or a member's when this pilot
    // is the CEO or a director -- the server's rule (Corps::Registry::Manages), as a mirror.
    bool ManagesFor(const std::string& owner) const;
    // Structure ownership (#468), as the layout says it: whether `owner` is this pilot or their
    // corporation ("corp:<id>"), and whether this pilot may hand it over -- their own, or their
    // corporation's when they are its CEO or a director (Corps::Registry::Commands).
    bool OursOwner(const std::string& owner) const;
    bool CommandsFor(const std::string& owner) const;
    // Who owns a layout object, as a player reads it: the server's name for it, or the pilot.
    std::string OwnerLabel(const Proto::EntityLayout& el) const;
    void        SendChat(const std::string& typed);  // a scripted line from --say
    bool        SubmitChat(const Chat::Prepared& message);
    void        AddChatLine(const Proto::ChatLine& line);
    void        ChatNotice(const std::string& text);  // a line from this client, to this pilot
    void        DrawGalaxyMap();                      // full-screen star map
    // The map's routes (#432), in GameMap.cpp: the sidebar's tabs, the right-click menu on a
    // star, and the itinerary (Navigation) -- planned here, flown by the server's route order.
    void        DrawMapSidebar(Ui::Layout& L, bool compact);
    void        DrawMapRoute(Ui::Layout& L, bool compact);
    void        HandleMapKeys();
    void        ToggleMapFavorite(const std::string& system);
    void        DrawMapCharts(Ui::Layout& L);          // the sidebar's Charts tab (#431 slice 16)
    void        SellChart(const std::string& system);  // to the faction docked at; "*": all
    void        OpenMapMenu(const std::string& system, Vector2 at);
    bool        PlotMapRoute(const std::string& system,
                             Navigation::Action action = Navigation::Action::Plot);
    bool        AddMapWaypoint(const std::string& system);
    void        StartMapRoute(const std::string& system = {});
    void        StopMapRoute();
    void        MapRouteChanged(bool wasActive);  // a flown route changed: fly the new one
    void        SelectMapSystem(const std::string& id);
    void        FocusMapSystem(const std::string& system);
    std::string MapSystemName(const std::string& id) const;
    double      NavigationMass() const;
    void        SaveNavigation();
    void        LoadNavigation(const std::string& server);
    void        DrawSensorScreen();  // the sensor grid (#123)
    void        LeaveSensor(bool revealTarget);
    // The sensor cell under a screen point, from the last picture drawn: the id of what is
    // in it (0 if nothing) and the world point at its centre. False off the grid.
    bool             SensorPick(Vector2 screen, int& id, Vector2& world) const;
    Sensor::Standing ViewerStanding() const;  // this pilot's standing, for the instruments
    // Why this pilot may not name that system (#513), in words; empty if they may. The same
    // rule the server applies (Names::NamingRefusal), over what the galaxy index tells.
    std::string NamingRefusal(const std::string& system) const;
    void        BeginNaming(const std::string& system);  // the name field, for that system
    std::string MapSelection() const;                    // the star the sidebar is about
    void        DrawMapSystemInfo(Ui::Layout& L);        // ...its facts, and Name this system
    void        HandleEscape();  // Esc belongs to the desk, down to the game menu
    void        DrawGameMenu();
    void        SaveTreatment();  // writes what was tuned in F10's panel

    // The windows in GameWindows.cpp (#297).
    void  SetLowGraphics(bool low);
    void  ApplyUiScale(float s);  // the player's own UI scale, saved; <= 0: the automatic one
    float AutoUiScale() const;    // what this screen suggests (#362)
    Color StandingColor(FactionId f) const;  // a faction as the instruments say it (#117)
    // ...and the shape that says it without colour (#362): radar, overview chips, brackets.
    static Ui::Mark StandingMark(Sensor::Allegiance a);

    void Undock();

    const WorldLoader::SystemInfo* CurrentSystemInfo() const;  // record of the current system
    // The security a player is shown for a system (#428): the server's live number where the
    // galaxy snapshot has one, the charted base otherwise. The banner and the map both ask.
    float ShownSecurity(const std::string& id, float base) const;
    // The share of a trade the markets here take (#431 slice 5): the holder corporation's tax,
    // from the galaxy snapshot, or the standard fee.
    double MarketFeeHere() const;
    bool   HostileToPlayerFaction(
          FactionId f) const;  // is the faction hostile to the player (reputation/wanted)

    // M4c: the client renders from the snapshot. The snapshot is built every frame
    // (world from the server + player state); windows/rendering read it, not the live objects
    // directly.
    void
    BuildClientSnapshot();  // client: receives snapshot/layout from the transport + player view
    // A gate can deliver the new layout before the next snapshot tick. Bench
    // scenes supply their own layout and contacts together.
    bool SystemViewReady() const
    {
        return bench_ || (!layout_.systemId.empty() && layout_.systemId == snapshot_.systemId);
    }
    void ApplyLayout(const Proto::SystemLayout& lay);  // client: accept the layout of a new system
    void ApplyLayoutDelta(const Proto::LayoutDelta& d);  // client: the system changed (#38)
    std::unique_ptr<Entity>
            MakeProxyFromLayout(const Proto::EntityLayout& el);  // proxy from layout
    Entity* FindEntityById(int id) const;  // live entity in the active system by id
    void ReconcileClientWorld();  // builds/updates the client's proxy entities from layout+snapshot
    // Both flight and docked views draw two snapshot intervals behind the world clock.
    Interpolation::Bracket SceneAt(double now) const { return interpolation_.Around(now - 0.1); }
    bool ScenePose(const Interpolation::Bracket& around, int id, Interpolation::Pose& pose) const;
    void
    ApplyTradeAcks(const Proto::Snapshot& s);  // net: credit revenue from the server's sale acks
    void BuildNetworkBeams();  // net: combat beams from the snapshot (server computes combat)

    Station*     StationById(int id) const;  // station by stable id (for missions)
    static float DockReach(const Entity& st);
    void         FlashMessage(const std::string& msg);  // short HUD notification

    bool ownsWindow_ = false;
    int  screenWidth_ = 1280;
    int  screenHeight_ = 720;

    // Galaxy index: system names, security, map positions and gate links. The server sends
    // it as a "universe" message at login, before the first layout, and again whenever it
    // changes (#206) -- a generated region exists only on the server, so the client's own
    // data/universe.json would not know it. Empty until that message arrives; everything
    // that reads it must cope. GalaxyState carries only per-system statistics.
    WorldLoader::Universe universe_;

    Entity* selected_ = nullptr;

    // The client's PREDICTION of the player ship. The authoritative one lives on the
    // server; this copy is stepped with the same Sim::StepPlayerShip and corrected by
    // every snapshot, then unacknowledged inputs are replayed on top of it.
    std::unique_ptr<Ship> playerShip_;
    Player                player_;
    MissionSystem         missions_;

    std::string dataDir_;  // folder with world data (universe/systems)
    // This machine's UI settings (the scale), and whether they may be written: not when the
    // file came from a newer build, nor when --uiscale set the scale for one run.
    std::string uiSettingsPath_;
    bool        uiSettingsWritable_ = true;
    bool        uiScaleLocked_ = false;

    float simAccumulator_ = 0.0f;  // accumulator for the fixed simulation step
    // The own ship as drawn: between its last two simulation steps, by how far the clock
    // has got towards the next one. Drawn at the latest step instead, it moved by zero
    // ticks in one frame and two in the next whenever frames and ticks drifted apart --
    // a couple of pixels of shudder at cruising speed, all the time.
    Vector2 shipPrevPos_ = { 0.0f, 0.0f };
    float   shipPrevHeading_ = 0.0f;
    Vector2 shipDrawPos_ = { 0.0f, 0.0f };
    float   shipDrawHeading_ = 0.0f;
    void    UpdateShipDrawPose();

    // The player's camera (#158). `camera_` is what it produced this frame -- kept as a plain
    // Camera2D because every draw call and every screen-to-world conversion already takes
    // one, and they have no business knowing how it was decided.
    Render::CameraRig rig_;
    Camera2D          camera_;
    bool    cameraSnap_ = true;  // snap instead of glide on the next frame (system change)
    Vector2 panLast_ = { 0.0f, 0.0f };
    void    DrawScaleBar();

    std::vector<BgStar> bgStars_;  // parallax-background stars
    // How far the sky has scrolled, in screen pixels, and where the camera was last frame.
    // Accumulated from the camera's motion on screen rather than computed from its world
    // position (#160): at a million units a position-based sky raced past whenever the
    // whole system was in view, and jumped whenever the zoom changed.
    Vector2    skyScroll_ = { 0.0f, 0.0f };
    Vector2    skyLastTarget_ = { 0.0f, 0.0f };
    bool       skyPrimed_ = false;
    Vector2    startWarpTarget_ = { 0.0f, 0.0f };
    int        startWarpFrames_ = -1;    // counts down to the --warp order; -1 when there is none
    int        startSelectFrames_ = -1;  // ...and to --select
    int        startDockFrames_ = -1;    // ...and to --dock, which then keeps at it until docked
    void       DriveStartDock();
    bool       startMenu_ = false;
    bool       startSelectShips_ = false;
    WorldClock worldClock_;  // the server's clock, eased (#192)

    // --shot: where the frame goes (empty when not shooting), and how many frames are left.
    std::string     shotPath_;
    int             shotFrames_ = 60;
    RenderTexture2D shotTarget_ = {};
    bool            shotTreated_ = false;  // --treated
    bool            hudHidden_ = false;    // --nohud
    bool            layoutFile_ = true;    // ui_layout.json read and written (UseNoLayoutFile)
    int             perfFrames_ = -1;      // --perf: frames left to measure; -1 when not
    int             perfTotal_ = 0;        // ...out of this many
    bool            perfOverlay_ = false;  // F9: the frame's cost on screen
    double          perfRolled_ = 0.0;     // when the overlay last closed a window
    void            DrawPerfOverlay();

    // The bench (#363). Null when not benchmarking.
    struct BenchRun;
    std::shared_ptr<BenchRun> bench_;  // shared: the type is complete only in GameBench.cpp
    bool                      BenchActive() const;
    double                    BenchTime() const;  // the frozen world clock
    void                      BenchWorld();       // the scene, in place of the world
    void                      BenchView();        // the camera, the ship and the selection
    bool                      BenchAfterFrame(bool drewScene);  // true when the run is over
    // Frame-time telemetry (#363): every few minutes a window of frames is timed and reported to
    // the server, if the player has not turned it off. Perf is on only while a window runs.
    int    telemetryState_ = 0;  // 0 waiting, 1 timing a window, 2 letting the GPU's figures arrive
    int    telemetryFrames_ = 0;
    double telemetryNext_ = 60.0;  // seconds of the clock (GetTime)
    void   TelemetryAfterFrame();

public:
    // The first report this many seconds after start (--report-after), to see one without waiting.
    void SetFirstReportAfter(double seconds) { telemetryNext_ = seconds; }

private:
    // The world's time as drawn: the server's clock, eased, or the bench's frozen one.
    double WorldNow();

    // How the world is presented (#35): the generated look is the only one (#123). Glyphs
    // live on in the sensor screen, which draws its own grid rather than through a backend.
    Render::ShapeBackend shapeBackend_;

    // The screen treatment (#120). The world goes through it; the HUD does too only if the
    // player says so, because it carries numbers they fly by. F10 opens its settings, and
    // each change is written to the file as it is let go of -- a look someone tuned and
    // lost on exit is a look they will not tune twice.
    // The shaders a material names (#121). Shared by the backends; null on a machine
    // whose driver refused them, which draws everything the way it drew before.
    Render::MaterialLibrary materials_;

    Render::Treatment treatment_;
    // The world blurred once a frame, under the windows of a glass theme, while the player has
    // "Blur behind windows" on (#297). Captured only when it will be used.
    Render::Backdrop       backdrop_;
    Render::TreatmentPanel lookPanel_;          // F10's window (#120)
    Ui::Layout             lowGraphicsLayout_;  // F10 while the passes are disabled by Low
    bool                   lookDirty_ = false;  // changed, not yet written to look.json
    void                   DrawTreatmentContent(const Ui::Frame& f);

    // Where the object the ship is holding station on (#157) currently is, from the
    // client's own proxies -- or null if it is holding station on nothing, or on something
    // this client cannot see. Interpolated, so it lags the server's answer by the render
    // delay; that is what the comment on StepPlayerShip is about. Its velocity comes from
    // the snapshots, for a follow (#298).
    const Sim::HoldTarget* HoldTarget() const;
    // Standing orders: hold station on an object at a distance until released (#157).
    void                    OrderHold(int mode, int targetId, float range);
    void                    ReleaseHold();
    mutable Sim::HoldTarget holdTarget_;

    // Radar state: zoom and absolute view center (does not follow the player).
    float   radarZoom_ = 1.0f;
    Vector2 radarCenter_ = { 0.0f, 0.0f };  // world point at the radar center
    bool    radarInit_ = false;             // center set to the player on first display
    bool    radarDragging_ = false;
    Vector2 radarDragLast_ = { 0.0f, 0.0f };
    Vector2 radarPressPos_ = { 0.0f, 0.0f };
    bool    radarDragMoved_ = false;
    // Click what was drawn. Keep only the screen positions and ids until the next frame.
    std::vector<std::pair<int, Vector2>> radarBlips_;
    int                                  radarFrame_ = -1;
    int                                  radarPressId_ = 0;

    GameMode mode_ = GameMode::Flying;
    Station* dockedStation_ = nullptr;  // station we're docked to
    Station* nearbyStation_ = nullptr;  // station within docking range (for the prompt)

    // Ore mining (extraction is server-side; here only the field for the beam render).
    AsteroidField* miningBeamField_ = nullptr;  // field currently being mined

    // The hangar is server-owned (#5): these read the snapshot rather than remembering
    // anything, so a purchase that the server refused does not show as a ship you have.
    int  CurrentShipIndex() const { return snapshot_.player.shipIndex; }
    bool OwnsShip(int catalogIndex) const;

    Proto::Command  cmd_;       // client: the player's intent this frame (from input)
    Proto::Snapshot snapshot_;  // snapshot of the player's system for rendering/UI (M4c)
    // The states snapshots arrive as deltas against (#349); acknowledged once a frame.
    Proto::SnapshotReceiver snapIn_;
    // Client↔server transport: netConn_ is the TCP link to the econserver host, and
    // clientLink_ is the end the client sends commands on and receives snapshots/layout from.
    std::unique_ptr<Net::TcpConnection> netConn_;
    bool protocolMismatchReported_ = false;  // say it once, not every frame
    // Why the game is over, from the server's Bye or the connection's own end (#400); Run
    // stops and shows it. Anything heard before the Bye means the login was accepted, so a
    // Bye after it is a session ended rather than a login refused (a wrong secret's Bye comes
    // after the handshake too, as the only answer).
    bool        heardFromServer_ = false;
    std::string endTitle_;
    std::string endReason_;
    // Where to begin (#342 S2): the server's offer to a pilot with no place in this galaxy.
    // Until it is answered there is no ship, and the screen is the choice.
    bool          choosingStart_ = false;
    Proto::Starts starts_;
    std::string   autoStart_;
    void          ChooseStart(const std::string& system);  // empty: any
    Ui::Layout    startLayout_;
    void          DrawStartChoice(bool choosing);
    ITransport*   clientLink_ = nullptr;
    // Client prediction/reconciliation of the own ship (M4e, per Gambetta):
    // inputs are numbered and kept until the server acks them, so unacked ones can be
    // replayed over the authoritative state (without snapping backward). No window in it,
    // so a test drives it against a Simulation (#358).
    Prediction prediction_;
    // Client-side proxy world entities: rendered instead of the server's live objects.
    // Statics are built from the received layout, dynamics (NPCs) from the snapshot; positions
    // are updated from the snapshot by id (M4d-3c). There is no local simulation to clone.
    std::vector<std::unique_ptr<Entity>> clientWorld_;
    // The static layer of the current system: the layout sent on entry, kept current by
    // the deltas that follow it (#38).
    Proto::LayoutMirror layout_;
    Proto::GalaxyState  galaxyState_;  // net: per-system stats for the galaxy map (M4e-3c)
    // Everything but the own ship is drawn "in the past", between two snapshots (M4e-2, #358).
    Interpolation interpolation_;

    // Combat (damage/cooldown are server-side; here only the weapon toggle and beam render).
    bool               weaponOn_ = false;
    bool               holdingFire_ = false;  // Space is down: group 1 is on while it is (#619)
    std::vector<Beam>  beams_;                // weapon beams for the current frame
    std::vector<Flash> flashes_;              // an impact's moment, for a couple of seconds (#617)

    // UI (#297). Every window, screen and popup is on the desk, which decides which is in
    // front, who the mouse belongs to this frame and what Esc closes. These are their ids;
    // the ones on the menu bar are registered in the bar's order.
    static constexpr const char* WIN_STATUS = "status";
    static constexpr const char* WIN_FLIGHT = "flight";
    static constexpr const char* WIN_TARGET = "target";
    static constexpr const char* WIN_OVERVIEW = "overview";
    static constexpr const char* WIN_RADAR = "radar";
    static constexpr const char* WIN_MISSIONS = "missions";
    static constexpr const char* WIN_MAP = "map";        // the full-screen galaxy map
    static constexpr const char* WIN_SENSOR = "sensor";  // the sensor screen (#123)
    static constexpr const char* WIN_SETTINGS = "settings";
    static constexpr const char* WIN_STATION = "station";  // docked: the station's own window
    static constexpr const char* WIN_MARKET = "market";
    static constexpr const char* WIN_HANGAR = "hangar";
    static constexpr const char* WIN_MENUBAR = "menubar";
    static constexpr const char* WIN_FLYOUT = "flyout";
    static constexpr const char* WIN_CONTEXT = "context";          // the right-click menu
    static constexpr const char* WIN_LOOK = "look";                // F10's treatment panel (#120)
    static constexpr const char* WIN_LOSS = "loss";                // a ship was lost (#344)
    static constexpr const char* WIN_SCANNER = "scanner";          // the ship's scanner (#346)
    static constexpr const char* WIN_CHAT = "chat";                // local and private chat (#347)
    static constexpr const char* WIN_CHAT_DOCKED = "chat_docked";  // ...where it is docked
    static constexpr const char* WIN_CORP = "corp";                // the corporation (#347)
    static constexpr const char* WIN_INVENTORY = "inventory";      // holds and storage (#472)
    static constexpr const char* WIN_TRADE = "trade";              // a trade with a pilot (#473)
    static constexpr const char* WIN_BOARD = "board";              // exchange contracts (#473)
    static constexpr const char* WIN_SESSION = "session";          // game menu (#432)
    const char*                  ChatWindow() const
    {
        return mode_ == GameMode::Docked ? WIN_CHAT_DOCKED : WIN_CHAT;
    }
    // The session menu can be dismissed at any time before an exit is confirmed.
    enum class Exit
    {
        None,
        Disconnect,
        Quit,
    };
    Exit        exit_ = Exit::None;
    Exit        confirmExit_ = Exit::None;
    int         gameMenuRow_ = 0;
    bool        localHost_ = false;
    std::string serverName_;

    Ui::Desk  desk_;
    Rectangle topBand_{};      // where the system plate and NEXT stand this frame (#668)
    Rectangle extraHint_{};    // NEXT when it cannot fit under the plate
    Rectangle quickBounds_{};  // compact menu below the system name, measured by DrawLocation
    // Where the player is, for the windows that belong somewhere: the station's while docked,
    // the ones that look at space while flying (WindowSpec::context).
    static constexpr const char* CTX_DOCKED = "docked";
    static constexpr const char* CTX_SPACE = "space";
    // The windows laid out by Ui::Layout rather than by hand (#297); each keeps its own,
    // because a layout remembers hover, scroll and what is being typed.
    Ui::Layout statusLayout_;
    Ui::Layout flightLayout_;
    Ui::Layout overviewLayout_{ 8192 };  // a row is seven elements, and a system has many rows
    Ui::Layout targetLayout_;
    Ui::Layout mapNameLayout_;  // the map's name field
    Ui::Layout mapLayout_;      // the map's heading, legend and news (#297)
    Ui::Layout sensorLayout_;   // the sensor screen's heading and legend
    // Docked (#297).
    Ui::Layout stationLayout_;
    Ui::Layout marketLayout_;
    Ui::Layout hangarLayout_;
    Ui::Layout lossLayout_;
    Ui::Layout scannerLayout_;  // (#346)
    // The Trade window (#473): its layout, the name typed, the good, amount, credits and chart
    // being put in, and when the offer last moved (a confirm waits a moment after it).
    Ui::Layout  tradeLayout_;
    std::string tradeWith_, tradeChart_, tradeWithSeen_;
    float       tradeAmount_ = 1.0f, tradeCredits_ = 0.0f;
    int         tradeGood_ = -1, tradeRevSeen_ = -1, tradeTab_ = 0;
    double      tradeChangedAt_ = 0.0;
    // Ships and structures that may go in a deal here (#473 slice 5), as the server last sent
    // them (on request, with a deal action "list"), the one chosen in each picker, and when they
    // were asked for. Shared by the Trade and Contracts windows; the pickers are each its own.
    std::vector<Proto::OfferView> offers_;
    std::vector<std::string>      destinations_;  // what a courier may be sent to (#648)
    double                        postingFee_ = 0.0;
    double                        offersAsked_ = -1000.0;
    bool                          offersHeard_ = false;
    int                           offersStation_ = 0;
    std::string                   tradeShip_, tradeStruct_, boardShip_, boardStruct_;
    void                          AskOffers();
    // A ship or structure of a bundle drawn as a block: title, the server's lines, the reason it
    // cannot be traded as it stands. `takeBack`: its id is put in a button that withdraws it.
    bool DrawOffer(Ui::Layout& L, const Proto::OfferView& o, const std::string& id, bool takeBack);
    // The Contracts window (#473): the line chosen, and the form: what is given, asked, to whom,
    // for how long, and whether as the corporation.
    Ui::Layout  boardLayout_;
    std::string boardTo_, boardSource_ = "hold";
    int         boardTab_ = 0, boardId_ = 0, giveGood_ = -1, askGood_ = 0;
    float       giveAmount_ = 0.0f, giveCredits_ = 0.0f, askAmount_ = 0.0f, askCredits_ = 0.0f;
    float       boardDays_ = 7.0f;
    bool        boardCorp_ = false;
    // A courier contract's form (#473 slice 4): goods to carry, where, the reward (the credits
    // given) and the collateral asked of the courier.
    std::string boardDest_;
    float       boardCollateral_ = 0.0f;
    int         lossSeen_ = 0;  // the last loss (Proto::LossView::seq) already shown (#344)
    // The inventory window (#472): the container shown, the good chosen in it, how many of it a
    // move carries (a new choice starts at all of it), and the filter typed.
    Ui::Layout  inventoryLayout_;
    std::string inventorySel_ = "hold";
    int         inventoryGood_ = -1;
    float       inventoryAmount_ = 0.0f;
    std::string inventoryAmountFor_;  // the container and good the amount was chosen for
    std::string inventoryFilter_;
    // Its Assets tab (#472 slice 9): everything the pilot keeps, as the server last sent it
    // (on request), the place chosen, and when it was asked for.
    int                           inventoryTab_ = 0;
    std::vector<Proto::AssetView> assets_;
    int                           assetSel_ = 0;
    double                        assetsAsked_ = -1000.0;
    bool                          assetsHeard_ = false;
    void                          DrawAssetsTab(Ui::Layout& L);
    float rentUnits_ = 0.0f;  // the rent field (#472), and the rent it was last set from
    int   rentFor_ = -1;
    int   marketSel_ = 0;
    // A sale held back for confirmation, and the purchase last asked for, whose acknowledgement
    // says if it came up short (#650). Neither is saved or sent.
    struct PendingSell
    {
        int         type = -1;
        int         amount = 0;
        std::string where;
    } pendingSell_;
    struct AskedBuy
    {
        int         type = -1;
        int         amount = 0;
        std::string where;
    } askedBuy_;
    float sellAmount_ = 0.0f;   // how much of the chosen commodity to sell
    int   sellAmountFor_ = -1;  // ...chosen for this row; another row starts at its hold
    float buyAmount_ = 1.0f;    // how much of it to buy (#343)
    int   hangarSel_ = -1;      // -1: the hull being flown
    // The hangar's Fit tab (#279): the fit being drawn up, the design it was drawn up from
    // (another one -- a refit landed, another hull -- starts it again), and the chosen socket.
    int                         hangarTab_ = 0;
    std::vector<Ships::FitLine> fitDraft_;
    std::string                 fitDraftFor_;
    int                         fitSel_ = 0;
    // The painter under the livery picker (#552): the paint being drawn up, the livery it was
    // drawn up from, and what the docked ship wears meanwhile (a preview, never sent).
    Paint::Paint pilotPaint_;
    std::string  pilotPaintFor_;
    std::string  paintPreview_;
    double       paintPreviewAt_ = -1.0;
    // ...and its design library (#279 step 3): the saved design chosen, and the name typed.
    std::string designSel_;
    std::string designName_;

    // Missions, radar and settings (#297).
    Ui::Layout  missionsLayout_;
    Ui::Layout  radarLayout_;
    Ui::Layout  settingsLayout_;
    Ui::Layout  menuLayout_;          // the menu bar down the left edge
    Ui::Layout  quickLayout_{ 128 };  // cargo and menu, under the system name
    Ui::Layout  locationLayout_;
    std::string menuToggle_;  // a menu button clicked while the bar was drawn: toggled next frame
    std::vector<Ui::ThemeEntry> themes_;  // the ones Settings offers, read once at start
    // --click X Y FRAME: where and on which frame, counted from the first.
    struct ScriptedClick
    {
        float x, y;
        int   frame;
        int   button;
    };
    std::vector<ScriptedClick> clicks_;
    struct ScriptedDrag
    {
        Vector2 from, to;
        int     frame, release;
    };
    std::vector<ScriptedDrag> drags_;  // --drag (#472)
    // --say TEXT FRAME: a chat line typed and sent on that frame (#347).
    struct ScriptedSay
    {
        std::string text;
        int         frame;
    };
    std::vector<ScriptedSay> says_;
    std::vector<ScriptedSay> flashesAt_;  // --flash (#649)
    std::vector<int>         scans_;      // --scan FRAME (#346)
    std::vector<int>         mineFieldsAt_, selectFieldsAt_;
    std::vector<int>         locksAt_, unlocksAt_, firesAt_;  // --lock, --unlock, --fire (#619)
    int                      frameIndex_ = 0;
    // Chat (#347): the lines heard, newest last; who is in the local channel; what is being
    // typed; whether the log follows its newest line (it stops when scrolled back);
    // whether Enter opened the field this frame; and whom /r answers.
    std::deque<Proto::ChatLine> chatLines_;
    Proto::ChatMembers          chatMembers_;
    Chat::Draft                 chatDraft_;
    bool                        chatRoster_ = false;
    bool                        chatFollow_ = true;
    bool                        chatOpening_ = false;
    std::string                 chatReplyTo_;
    Ui::Layout                  chatLayout_{ 4096 };
    // The police budget fields of the corporation window, by system (#431 slice 11).
    std::map<std::string, std::string> corpPolice_;
    std::string structureTransfer_;  // the docked structure's window: to whom (#468)
    std::map<std::string, std::string> corpPatrolThreshold_;  // by system (#431 slice 12)
    std::map<std::string, std::string> corpPatrolAllow_;
    // The corporation (#347): this pilot's, as the server last said; the window's fields; the
    // member chosen in its list.
    Proto::CorpView    corpView_;
    CorpUi::Membership corpMembership_;
    bool               corpConfirmReady_ = false;
    std::string        corpName_, corpTicker_, corpInvitee_;
    std::string        corpEnemy_;    // the enemy field: a faction or a ticker (#466)
    std::string        corpTax_;      // the tax field, in percent (#431 slice 5)
    int                corpTab_ = 0;  // members, treasury, policy
    std::string        corpAmount_;   // the treasury tab's amount field
    Ui::Layout         corpLayout_{ 4096 };
    void               PlayScriptedClicks();
    std::string themeToUse_;       // chosen in Settings while it was drawn: switched to next frame
    int         missionsTab_ = 0;  // 0 the missions taken, 1 the docked station's board
    bool        missionsForward_ = false;  // opened on docking: to the front of its stack
    bool        stationBoard_ = false;     // put away only what docking opened
    // The panels that were open when the ship docked, back to front: they stay in front of the
    // station's windows, which come in behind what the pilot already had out (#555).
    std::vector<std::string> openBeforeDock_;
    bool                     fitForward_ = false;  // --fit: the hangar to the front, once docked
    bool        marketForward_ = false;            // --market: the market to the front, once docked
    int         missionOffer_ = 0;   // the board's stable offer id, never a row number
    int         activeMission_ = 0;  // the active index the server expects
    int         handInRequested_ = -1;
    unsigned    missionRevision_ = 0;  // a stale hit must not activate a replacement row
    double      missionRequestTime_ = -1.0;
    bool        MissionPending() const;
    std::string missionDetails_;  // reset scrolling only when inspecting a different job
    Rectangle   radarScope_ = { 0.0f, 0.0f, 0.0f, 0.0f };  // where the radar's picture was drawn
    int         settingsTab_ = 0;
    Controls::KeyBindings bindings_;
    std::set<int>         mutedMotion_;  // keys held while typing or assigning, until released
    int                   bindingEdit_ = KEY_NULL;
    bool                  restoreKeys_ = false;
    std::string           bindingError_;
    int                   keyPage_ = 0;
    bool                  reviewLayout_ = false;
    // The paint budgets shown on the sliders while either is held, in million pixels (#553).
    float paintDraft_ = 0.5f;
    float builtDraft_ = 0.5f;
    bool  budgetDragging_ = false;
    // The UI scale while its slider is held: applied on release, because a scale applied
    // while dragging moves the slider out from under the cursor.
    float scaleDraft_ = 1.0f;
    bool  scaleDragging_ = false;
    // The overview's tab and sort (#157), kept across frames and windows being reopened.
    int           overviewTab_ = 0;           // into Overview::AllFilters()
    Ui::TableSort overviewSort_{ 2, false };  // by distance
    // The range the selected-item window holds at, for orbit, keep and follow (#298): the
    // player's own, starting from the target's default and kept until the target changes.
    float       holdRange_ = 0.0f;
    int         holdRangeFor_ = 0;  // the target it was chosen for
    std::string HoldRangeField() const { return "range/" + std::to_string(holdRangeFor_); }
    // The rules of engagement being edited in that window (#340): the structure's as the
    // layout last said, until the player changes them and they are sent.
    int         defenceFor_ = 0;
    float       defenceThreshold_ = 0.0f;
    std::string defenceList_;
    Defence     defenceSeen_;  // what the layout said when they were read from it

    std::string pilotName_;    // the account this client logged in as
    std::string mapSelected_;  // the star last clicked on the map (#513); empty -- where we are
    std::string nameTarget_;   // the system the name field is for
    std::string nameBuf_;      // the map's name field (#145), while it has the keyboard

    // The sensor screen (#123): V opens it, the wheel steps its range. It covers the world
    // view and the windows while open, and the flight keys keep working, because flying by
    // instruments is the point of having them. The picture and where it was drawn are kept
    // for the next frame's clicks.
    float           sensorRange_ = Sensor::DefaultRange();
    Sensor::Picture sensorPicture_;
    Vector2         sensorOrigin_ = { 0.0f, 0.0f };  // screen point of cell (0, 0)'s corner
    float           sensorCellPx_ = 0.0f;
    Vector2         sensorCentre_ = { 0.0f, 0.0f };  // world point the picture is centred on
    Rectangle       sensorArea_ = { 0.0f, 0.0f, 0.0f, 0.0f };  // the room the layout gave the grid

    // Short notification (saved/loaded).
    std::string flashMsg_;
    float       flashTimer_ = 0.0f;
    // Map interactivity: zoom and view center (in mapPos coordinates).
    float   galaxyZoom_ = 1.0f;
    Vector2 galaxyCenter_ = { 0.0f, 0.0f };
    bool    galaxyInit_ = false;
    // The picture's size the first view was fitted to, while nobody has zoomed or panned:
    // the window settles over its first frames, and a fit to a size it then left cut the
    // neighbourhood off at the top (#427). Zero once the player has moved the view.
    Vector2        galaxyFitSize_ = { 0.0f, 0.0f };
    Ui::PanGesture galaxyPan_;
    // The itinerary (#432), and where it is kept: ui_navigation.json beside the executable,
    // under "server/pilot". A file this build cannot read is left alone, never overwritten.
    Navigation  navigation_;
    int         mapTab_ = 0;  // the sidebar: route, favourites, legend, charts
    bool        revealMapSelection_ = false;
    bool        mapDetails_ = false;  // map and inspector share the same space at high scale
    std::string navigationKey_;
    bool        navigationWritable_ = true;
    std::string mapNotice_;              // why the last thing asked of the map could not be done
    mutable std::string navMassDesign_;  // NavigationMass, kept by design id
    mutable double      navMass_ = 0.0;

    ContextMenu contextMenu_;  // right-click action menu on an object
};
