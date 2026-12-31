// Game — lifecycle, the frame loop, and turning input into commands.
//
// Game is split across three translation units rather than one 2000-line file. They
// implement the same class and share its state; the split is by what the code is doing,
// so that finding "how does a click become an order" does not mean scrolling past the
// station screen. See GameNet.cpp and GameHud.cpp.
#include "core/Game.h"
#include "core/FirstFlight.h"
#include "ui/Drag.h"
#include "render/Perf.h"
#include "core/GameBench.h"
#include "core/GraphicsSettings.h"
#include "sim/NamingRule.h"
#include "sim/Observation.h"
#include "sim/PlayerStep.h"
#include "sim/WarpPath.h"
#include "sim/WorldRules.h"

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/DataDir.h"
#include "core/EntryMenu.h"
#include "core/Version.h"
#include "core/ErrorScreen.h"
#include "core/World.h"
#include "core/WorldLoader.h"
#include "core/Actions.h"
#include "entities/Star.h"
#include "entities/Planet.h"
#include "entities/Station.h"
#include "entities/AsteroidField.h"
#include "entities/NpcShip.h"
#include "entities/Nebula.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/Structure.h"
#include "economy/Resource.h"
#include "ui/Controls.h"
#include "ui/Input.h"
#include "ui/Paint.h"
#include "ui/UiTheme.h"
#include "render/Textures.h"
#include "raymath.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <string>
#include <algorithm>
#include <fstream>

// How close counts as docking range is the station's own reach, from its archetype -- the
// rule the server applies. A constant here was a second copy that would have stopped
// agreeing the moment stations grew (#159).
float Game::DockReach(const Entity& st)
{
    const Archetype* a = st.GetArchetype();
    return st.GetSize() + (a != nullptr ? a->dockRange : 0.0f);
}

// The same for a wreck: its salvage reach is its archetype's, as the server and the agent's
// salvage tool measure it.
static float SalvageReach(const Entity& wreck)
{
    const Archetype* a = wreck.GetArchetype();
    return wreck.GetSize() + (a != nullptr ? a->salvageRange : 0.0f);
}

// Player combat and mining are now server-side (Simulation::StepPlayerFire/StepPlayerMining);
// the weapon range for rendering the targeting circle is Sim::PLAYER_WEAPON_RANGE.

Game::Game(std::unique_ptr<Net::TcpConnection> conn) : player_(500.0), netConn_(std::move(conn))
{
    // Both the direct command and the entry screen supply a live connection.
    clientLink_ = netConn_.get();

    ownsWindow_ = !IsWindowReady();
    if (ownsWindow_)
    {
        SetConfigFlags(FLAG_WINDOW_RESIZABLE);
        InitWindow(screenWidth_, screenHeight_, Version::NAME);
    }
    else
    {
        screenWidth_ = GetScreenWidth();
        screenHeight_ = GetScreenHeight();
    }
    SetWindowMinSize(960, 600);
    SetTargetFPS(60);
    // raylib quits on Esc unless told otherwise. Here Esc closes what is on top
    // (HandleEscape), then opens the session menu.
    SetExitKey(KEY_NULL);

    // Presentation data: factions, archetypes, materials. Found by main() (DataDir.h): the
    // source data/ in a dev build run from its build tree, else the copy beside the exe.
    dataDir_ = DataDir::Path();
    // The interface: this machine's UI scale and theme, and the fonts the theme names (#297).
    {
        std::string error;
        uiSettingsPath_ = std::string(GetApplicationDirectory()) + "ui_settings.json";
        uiSettingsWritable_ = Ui::LoadUiSettings(uiSettingsPath_, error);
        if (!uiSettingsWritable_)
            TraceLog(LOG_WARNING, "UI settings: %s", error.c_str());
        if (!bindings_.Load(Ui::BindingSettings()))
        {
            Ui::SetBindingSettings({});
            TraceLog(LOG_WARNING, "Invalid key assignments. Using defaults.");
        }
        // No scale chosen yet: start from what this screen suggests (#362). A choice in
        // Settings always wins, and --uiscale overrides both for one run.
        if (!Ui::UserScaleChosen())
            Ui::UseAutoUserScale(AutoUiScale());
    }
    Ui::LoadAssets(dataDir_, Ui::ThemeSetting());
    themes_ = Ui::ListThemes(Ui::ThemeDir());
    if (!Factions::Load(dataDir_ + "factions.json"))  // faction properties/relations
        TraceLog(LOG_ERROR, "Factions: %s", Factions::Error().c_str());
    if (!Goods::Load(dataDir_ + "goods.json"))  // what the market lists, in the server's order
        TraceLog(LOG_ERROR, "Goods: %s", Goods::Error().c_str());
    // Before any entity exists -- and the player's own ship is one. It used to be built
    // seventeen lines above this call, under this same comment, which made it the one
    // object in the client with no archetype: no glyph, no sprite, no components (#127).
    if (!Archetypes::Load(dataDir_ + "archetypes.json"))
        TraceLog(LOG_ERROR, "Archetypes: %s", Archetypes::Error().c_str());
    // What can be built, for the menu (#39). The server decides; without the file the menu
    // simply offers nothing.
    if (!Blueprints::Load(dataDir_ + "blueprints.json"))
        TraceLog(LOG_WARNING, "Blueprints: %s", Blueprints::Error().c_str());
    // No galaxy index here: the server sends it at login (#206), before the first layout.
    if (!Render::Materials::Load(dataDir_ + "materials.json"))
        TraceLog(LOG_WARNING, "Materials: %s", Render::Materials::Error().c_str());
    materials_.Load(dataDir_);  // one shader per material (#121)
    shapeBackend_.SetMaterials(&materials_);
    treatment_.Load(dataDir_);  // shaders and the pass chain (#120); safe if neither exists
    backdrop_.Load(dataDir_);   // the blur under glass windows (#297); coarser without its shader

    // The authoritative ship lives on the server. This one is the client's prediction of
    // it: the same Ship type, stepped with the same Sim::StepPlayerShip, corrected by
    // every snapshot. Its starting position is a placeholder until the first snapshot.
    playerShip_ = std::make_unique<Ship>(Vector2{ 0.0f, 3000.0f }, GetShipCatalog()[0].stats);

    camera_ = {};
    camera_.target = playerShip_->GetPosition();
    camera_.offset = { screenWidth_ / 2.0f, screenHeight_ / 2.0f };
    camera_.rotation = 0.0f;
    camera_.zoom = 1.0f;
    rig_.SetViewport((float)screenWidth_, (float)screenHeight_);
    rig_.Snap(playerShip_->GetPosition());

    // No system is loaded here: which system we are in, and everything in it, arrives
    // from the server as a SystemLayout followed by snapshots (ApplyLayout).

    SetupWindows();

    // Parallax-background stars: base positions in a large tile, varied depth
    // and brightness. The tile is larger than any window — stars wrap around it.
    for (int i = 0; i < 220; i++)
    {
        BgStar s;
        s.base = { (float)GetRandomValue(0, 2560), (float)GetRandomValue(0, 1440) };
        s.depth = GetRandomValue(15, 70) / 100.0f;  // 0.15..0.70
        s.shade = (unsigned char)GetRandomValue(70, 180);
        bgStars_.push_back(s);
    }
}

Game::~Game()
{
    Ui::Drag::Cancel();  // A dropped payload may never carry over to another pilot.
    netConn_.reset();    // close the socket; main() unloads winsock after we're gone
    Tex::Unload();
    backdrop_.Unload();
    // Every shader and render target before the window: the members' own destructors run
    // after this body, when the GL context is gone, and a driver that minds (Mesa) crashed
    // on every exit there. Unloading twice is nothing.
    shapeBackend_.Unload();
    treatment_.Unload();
    materials_.Unload();
    Ui::UnloadAssets();
    if (ownsWindow_)
        CloseWindow();
}
void Game::Run()
{
    bool drewScene = false;
    while (exit_ == Exit::None && !WindowShouldClose())
    {
        Render::Perf::BeginFrame();
        float dt = GetFrameTime();
        // The frame just drawn, for the governor of built objects' look (#618): it takes the look
        // down a step if solids in view are what the frame cannot afford. Not while a picture
        // or a measurement is being taken, which a slow machine would otherwise change.
        shapeBackend_.SetGovernor(shotPath_.empty() && perfFrames_ < 0 && !bench_);
        // A map covering the dock has no new counts from the backend. Do not charge
        // that frame to the last visible station.
        if (drewScene)
            shapeBackend_.NoteFrame(dt);
        drewScene = false;
        PlayScriptedClicks();

        // Pick up the current window size (it may have been resized with the mouse).
        screenWidth_ = GetScreenWidth();
        screenHeight_ = GetScreenHeight();
        rig_.SetViewport((float)screenWidth_, (float)screenHeight_);

        // Debug commands (work in any mode).
        if (IsKeyPressed(KEY_F11) && !EditingKey())
            ToggleBorderlessWindowed();
        if (IsKeyPressed(KEY_F9) && !EditingKey())  // what a frame costs (#296)
        {
            perfOverlay_ = !perfOverlay_;
            if (perfFrames_ < 0)
                Render::Perf::Enable(perfOverlay_);
            perfRolled_ = GetTime();
        }

        // A start offer can arrive in the network pump below. Answering it also changes
        // choosingStart_ immediately. Keep one screen in charge until the end of the frame.
        const bool choosing = choosingStart_;
        const bool entering = choosing || snapshot_.systemId.empty();
        if (!entering)
            HandlePlayInput(dt);

        // The simulation runs at a fixed step, separate from the render rate.
        // The accumulator is clamped against the "spiral of death" on frame drops.
        // The world itself is computed by econserver; the client only sends commands,
        // predicts its own ship, and draws received snapshots.
        simAccumulator_ += dt;
        // The server accepts a burst this large and no larger; see Sim::MAX_CATCHUP_SECONDS.
        if (simAccumulator_ > Sim::MAX_CATCHUP_SECONDS)
            simAccumulator_ = Sim::MAX_CATCHUP_SECONDS;
        while (simAccumulator_ >= SIM_DT)
        {
            if (mode_ == GameMode::Flying && !entering)
            {
                // CLIENT-SIDE PREDICTION of the own ship's movement (core/Prediction.h). The
                // input is numbered, kept until the server acks it, and the ship stepped by
                // the same StepPlayerShip the server uses; every snapshot then replays the
                // unacked ones over the authoritative state. The world (NPCs) is not
                // simulated — it arrives via snapshots.
                shipPrevPos_ = playerShip_->GetPosition();
                shipPrevHeading_ = playerShip_->GetHeading();
                const Proto::Command& sent =
                    prediction_.Predict(*playerShip_, cmd_, [this] { return HoldTarget(); });
                cmd_.seq = sent.seq;
                clientLink_->Send(Proto::EncodeCommand(sent));
                // Edge toggles and a navigation mode last one tick; the axes are held. One-shot
                // verbs are not on this command: they go out as actions when asked for (#354).
                cmd_.toggleStabilizer = cmd_.toggleMining = false;
                cmd_.navMode = 0;
            }
            simAccumulator_ -= SIM_DT;
        }

        // Client↔server boundary: the snapshot (world + market + player) comes from
        // econserver and the client picks it up here. We build the snapshot both in
        // flight and while docked; proxy-world reconciliation only in flight.
        BuildClientSnapshot();
        if (bench_)
            BenchWorld();
        // The server said goodbye, or the link is gone without a word: either way there is
        // nothing more to play, and the reason is shown rather than the last snapshot frozen
        // (#400). A Bye was read above, before the end of the socket behind it.
        if (endReason_.empty() && netConn_ && !netConn_->Alive())
        {
            endTitle_ = heardFromServer_ ? "Connection lost" : "Could not join the server";
            endReason_ = "The connection to the server ended (" + netConn_->CloseReason() +
                         "). The server may have stopped or restarted, or the network dropped.";
        }
        if (!endReason_.empty())
            break;
        // The camera is the player's (#158): it follows the ship until they look away, and
        // pulls back while the ship is in warp. A change of system snaps it, because there
        // is nothing between the old position and the new one to glide across.
        if (mode_ == GameMode::Flying && SystemViewReady())
        {
            ReconcileClientWorld();
            UpdateShipDrawPose();
            if (cameraSnap_)
            {
                rig_.Snap(shipDrawPos_);
                cameraSnap_ = false;
            }
            // The camera follows the ship as drawn, or the ship shudders against it.
            rig_.Update(dt, shipDrawPos_, playerShip_->IsWarping());
            camera_ = rig_.Camera();
            if (bench_)
                BenchView();
            BuildNetworkBeams();  // combat beams — from the snapshot (server computes combat)

            // Mining beam: the server reports mining in the snapshot — draw a beam to the nearest
            // field within mining range (visual only; extraction is server-side). Radius as in the
            // core (40).
            miningBeamField_ = nullptr;
            if (snapshot_.player.mining)
            {
                Vector2 pp = playerShip_->GetPosition();
                for (auto& e : clientWorld_)
                {
                    if (e->GetKind() != EntityKind::Field)
                        continue;
                    AsteroidField* f = static_cast<AsteroidField*>(e.get());
                    float          dx = f->GetPosition().x - pp.x;
                    float          dy = f->GetPosition().y - pp.y;
                    if (sqrtf(dx * dx + dy * dy) <= f->GetSize() + 40.0f)
                    {
                        miningBeamField_ = f;
                        break;
                    }
                }
            }
        }

        Render::Perf::Mark(Render::Perf::Phase::Update);

        const bool shooting = !shotPath_.empty();
        if (shooting && shotTarget_.id == 0)
            shotTarget_ = LoadRenderTexture(screenWidth_, screenHeight_);
        // A glass theme can draw the world in Capture, so apply the choices before that too.
        const GraphicsSettings graphics = CurrentGraphics(treatment_.Config());
        materials_.SetPaintBudget(graphics.paintBudget * 1000000.0f);
        materials_.SetBuiltBudget(graphics.builtBudget * 1000000.0f);
        shapeBackend_.SetBuiltLook(graphics.builtLook);
        // Only glass panels sample the blurred world (#297). The session menu
        // leaves the ship or berth in focus and replaces all the instruments.
        const bool session = !entering && desk_.IsOpen(WIN_SESSION);
        const bool blur = !entering && !session && mode_ == GameMode::Flying && !hudHidden_ &&
                          graphics.blur && Ui::CurrentTheme().style.blurs;
        if (blur)
            backdrop_.Capture(screenWidth_, screenHeight_, [this]() { DrawWorld(); });
        Ui::SetBackdrop(blur ? Ui::Backdrop{ &backdrop_.Blurred(),
                                             { (float)screenWidth_, (float)screenHeight_ } }
                             : Ui::Backdrop{});
        BeginDrawing();
        if (shooting)
            BeginTextureMode(shotTarget_);
        ClearBackground(BLACK);

        // Everything between Begin and End goes through the chain. The HUD is drawn
        // inside or outside it depending on the setting, because it carries numbers people
        // fly by and a pixelated fuel gauge is a worse game (#120).
        const bool treatment = graphics.treatment && treatment_.Available();
        const bool treatHud = treatment && treatment_.Config().treatHud;
        const bool flying = (mode_ == GameMode::Flying);
        // Keep the docked view and its windows together. Pay for a full-screen treatment
        // over the berth only when the player asked for it on the interface.
        const bool useChain = treatment && (flying || treatHud) && (!shooting || shotTreated_);

        if (entering)
            DrawStartChoice(choosing);
        else
        {
            if (useChain)
                treatment_.Begin(screenWidth_, screenHeight_, shooting ? &shotTarget_ : nullptr);
            // Use the world-only framing for this draw without changing the pilot's HUD.
            const bool hidden = hudHidden_;
            hudHidden_ = hidden || session;
            drewScene = flying;
            if (flying && blur)
                backdrop_.Present();
            else if (flying)
                DrawWorld();
            else
                drewScene = DrawStationHall();
            hudHidden_ = hidden;
            if (treatHud && !session)
                DrawHud();
            if (useChain)
                treatment_.End();
        }
        Render::Perf::Mark(Render::Perf::Phase::Treatment);

        if (!entering && !session)
        {
            if (!treatHud)
                DrawHud();

            // Above everything, and never treated: a settings screen seen through the effect
            // it is adjusting is a settings screen you cannot read while adjusting it.
            desk_.Draw(Ui::Layer::Overlay);
            TakeWorldDrop();   // a good let go over no window: jettisoned (#472)
            Ui::Drag::Draw();  // what is being dragged, over everything (#472)
        }
        if (session)
            desk_.Draw(Ui::Layer::Session);
        if (perfOverlay_ && !session)
            DrawPerfOverlay();
        Render::Perf::Mark(Render::Perf::Phase::Hud);

        if (shooting)
        {
            EndTextureMode();
            if (--shotFrames_ <= 0)
            {
                Image shot = LoadImageFromTexture(shotTarget_.texture);
                ImageFlipVertical(&shot);  // a render texture is stored upside down
                ImageFormat(&shot, PIXELFORMAT_UNCOMPRESSED_R8G8B8);  // no stray alpha
                if (!ExportImage(shot, shotPath_.c_str()))
                    TraceLog(LOG_WARNING, "Could not write %s", shotPath_.c_str());
                UnloadImage(shot);
                UnloadRenderTexture(shotTarget_);
                EndDrawing();
                if (perfFrames_ >= 0)
                {
                    Render::Perf::Mark(Render::Perf::Phase::Present);
                    Render::Perf::EndFrame();
                    Render::Perf::Roll();
                    std::fprintf(stderr, "perf (shot, treatment %s) %dx%d\n%s",
                                 useChain ? "on" : "off", screenWidth_, screenHeight_,
                                 Render::Perf::Report(Render::Perf::Last()).c_str());
                }
                break;
            }
        }
        EndDrawing();
        if (!entering)
            desk_.Persist();  // a window moved, opened or closed: the layout is written now
        Render::Perf::Mark(Render::Perf::Phase::Present);
        Render::Perf::EndFrame();
        if (bench_ && BenchAfterFrame(drewScene))
            break;
        TelemetryAfterFrame();

        // The overlay averages over a second; --perf over the second half of its run.
        if (perfOverlay_ && perfFrames_ < 0 && GetTime() - perfRolled_ >= 1.0)
        {
            Render::Perf::Roll();
            perfRolled_ = GetTime();
        }
        if (perfFrames_ >= 0)
        {
            perfFrames_--;
            if (perfFrames_ == perfTotal_ / 2)
                Render::Perf::Roll();  // the first half was the connection settling
            if (perfFrames_ == 0 && shotPath_.empty())
            {
                Render::Perf::Roll();
                std::fprintf(stderr, "perf (treatment %s) %dx%d\n%s", treatment ? "on" : "off",
                             screenWidth_, screenHeight_,
                             Render::Perf::Report(Render::Perf::Last()).c_str());
                break;
            }
        }
    }
    // The entry screen can repair an ordinary refused login in place. Keep the
    // dedicated error screen for CLI, a link to a different build or a lost session.
    if (!endReason_.empty() && (ownsWindow_ || heardFromServer_ || endReason_.size() > 120 ||
                                !ErrorScreen::FindLink(endReason_).empty()))
        ErrorScreen::Show({ endTitle_, endReason_ }, shotPath_);
}

void Game::ChooseStart(const std::string& system)
{
    Proto::ChooseStart c;
    c.system = system;
    clientLink_->Send(Proto::EncodeChooseStart(c));
    choosingStart_ = false;  // the ship, its system and its first snapshot follow
}

// Until the first snapshot, only the offer can take a click. A returning pilot
// and an automatic start both pass straight through the waiting screen.
void Game::DrawStartChoice(bool choosing)
{
    for (const BgStar& s : bgStars_)
        DrawPixelV({ fmodf(s.base.x, (float)screenWidth_), fmodf(s.base.y, (float)screenHeight_) },
                   Color{ s.shade, s.shade, s.shade, 255 });
    const auto& t = Ui::CurrentTheme();
    const float scale = Ui::Scale();
    const auto  rows = choosing && !starts_.randomOnly ? starts_.options.size() : 0;
    const float w = std::min(screenWidth_ - 32.0f, (rows ? 900.0f : 420.0f) * scale);
    const float h =
        std::min(screenHeight_ - 32.0f, (rows ? 115.0f + 65.0f * rows : 152.0f) * scale);
    const Rectangle area{ (screenWidth_ - w) / 2, (screenHeight_ - h) / 2, w, h };
    auto&           L = startLayout_;
    L.Begin(Ui::Frame(area, choosing));
    if (choosing)
    {
        if (const auto answer = FirstFlight::Choices(L, starts_))
            ChooseStart(answer->system);
    }
    else
        L.Column(Ui::Box().Grow().Align(Ui::Align::Center, Ui::Align::Center), [&]
                 { L.Text("Joining the galaxy...", Ui::TextStyle::Body().Tint(t.colors.dim)); });
    L.End();
    L.Draw(true);
}

void Game::CancelKeyEdit()
{
    bindingEdit_ = KEY_NULL;
    restoreKeys_ = false;
    bindingError_.clear();
}

void Game::ApplyBindings(const Controls::KeyBindings& next)
{
    Ui::SetBindingSettings(next.Overrides());
    if (!SaveSettings())
    {
        Ui::SetBindingSettings(bindings_.Overrides());
        bindingError_ = "Could not save your keys. The previous assignments are still active.";
        return;
    }
    bindings_ = next;
    CancelKeyEdit();
}

// The prompt owns the entire frame, even when Esc or a successful change closes it.
// Otherwise the same press could open chat, fire a weapon or close the window.
bool Game::HandleKeyEdit()
{
    if (!EditingKey())
        return false;
    const auto& layout = desk_.Layout();
    const int   h = layout.Find(WIN_SETTINGS);
    const bool  click =
        IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
    if (hudHidden_ || settingsTab_ != 3 || h == Ui::DeskLayout::NONE || !layout.Shown(h) ||
        layout.Collapsed(h) || desk_.KeyboardTaken() || (click && !desk_.Owns(WIN_SETTINGS)) ||
        IsKeyPressed(KEY_ESCAPE))
    {
        CancelKeyEdit();
        return true;
    }
    // Let Cancel, window controls and tab changes win a simultaneous key press.
    if (restoreKeys_ || click)
        return true;
    const int key = GetKeyPressed();
    if (key == KEY_NULL)
        return true;
    const bool chord = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ||
                       IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT) ||
                       IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT) ||
                       IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
    if (chord || GetKeyPressed() != KEY_NULL)
    {
        bindingError_ = "Press one key without a modifier.";
        return true;
    }
    Controls::KeyBindings next = bindings_;
    bindingError_ = next.Assign(bindingEdit_, key);
    if (bindingError_.empty())
        ApplyBindings(next);
    return true;
}

void Game::HandlePlayInput(float dt)
{
    // Which windows are there at all: the station's while docked, space's while flying
    // (#297). Then who the mouse belongs to this frame, decided once for everything: a
    // click reaches the window in front of it and nothing behind.
    // A board opened at docking would otherwise displace the overview on departure.
    // Leave the pilot's own mission window alone, including a tab they took out,
    // pinned or closed and opened again here. Check before the station tabs go away.
    if (stationBoard_)
    {
        const auto& layout = desk_.Layout();
        const int   h = layout.Find(WIN_MISSIONS);
        if (!desk_.IsOpen(WIN_MISSIONS) || layout.Pinned(h) ||
            (layout.Moving() && layout.Owner() == h))
            stationBoard_ = false;
        else if (mode_ == GameMode::Flying)
        {
            desk_.SetOpen(WIN_MISSIONS, false);
            stationBoard_ = false;
        }
    }
    desk_.SetContext(CTX_DOCKED, mode_ == GameMode::Docked);
    desk_.SetContext(CTX_SPACE, mode_ == GameMode::Flying);
    // Opened on docking for what there is to do, it is a tab of the market (#364): the
    // station's windows came back in front of it just now, so it is brought forward.
    if (missionsForward_)
    {
        missionsForward_ = false;
        const int h = desk_.Layout().Find(WIN_MISSIONS);
        if (h != Ui::DeskLayout::NONE && desk_.IsOpen(WIN_MISSIONS) && !desk_.Layout().Shown(h) &&
            !desk_.Layout().Covered(h))
            desk_.Raise(WIN_MISSIONS);
    }
    // --fit: after the missions, so the hangar is the tab in front of the docked stack.
    if (fitForward_ && mode_ == GameMode::Docked)
    {
        fitForward_ = false;
        hangarTab_ = 1;
        const int h = desk_.Layout().Find(WIN_HANGAR);
        if (!desk_.IsOpen(WIN_HANGAR))
            desk_.SetOpen(WIN_HANGAR, true);
        else if (h != Ui::DeskLayout::NONE && !desk_.Layout().Shown(h) &&
                 !desk_.Layout().Covered(h))
            desk_.Raise(WIN_HANGAR);
    }
    if (marketForward_ && mode_ == GameMode::Docked)  // --market, the same way
    {
        marketForward_ = false;
        const int h = desk_.Layout().Find(WIN_MARKET);
        if (!desk_.IsOpen(WIN_MARKET))
            desk_.SetOpen(WIN_MARKET, true);
        else if (h != Ui::DeskLayout::NONE && !desk_.Layout().Shown(h) &&
                 !desk_.Layout().Covered(h))
            desk_.Raise(WIN_MARKET);
    }
    // What was open before docking stays in front of what docking opens (#555): after
    // every forward above, in the order it had.
    if (!openBeforeDock_.empty() && mode_ == GameMode::Docked)
    {
        for (const std::string& id : openBeforeDock_)
            desk_.Raise(id);
        openBeforeDock_.clear();
    }
    // Last frame's menu press can change the area that takes the mouse this frame.
    if (!bench_)
        HandleMenuBar();
    desk_.BeginFrame();

    const bool menuWasOpen = desk_.IsOpen(WIN_SESSION);
    const bool editing = HandleKeyEdit();
    if (!editing && !menuWasOpen && IsKeyPressed(KEY_F10))  // screen treatment (#120)
        desk_.Toggle(WIN_LOOK);
    if (!editing)
        HandleEscape();
    // Keep the frame of both opening and dismissing the menu out of gameplay.
    const bool menu = menuWasOpen || desk_.IsOpen(WIN_SESSION);
    desk_.HandleMouse();  // raising, dragging and closing windows
    // Take the keyboard before flight hotkeys see the first letter. The field
    // suppresses just this opening Enter, even if a draft was left in it (#710).
    chatOpening_ = false;
    if (!menu && !editing && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) && !bench_ &&
        !hudHidden_ && !desk_.KeyboardTaken() && !desk_.IsOpen(WIN_FLYOUT) &&
        !desk_.IsOpen(WIN_CONTEXT))
    {
        // A screen covering chat (map or sensors) must never leave a request
        // to take focus later, after the pilot returns to flight.
        const char* chat = ChatWindow();
        const auto& layout = desk_.Layout();
        const int   h = layout.Find(chat);
        if (h != Ui::DeskLayout::NONE && layout.Available(h) && !layout.Covered(h))
        {
            desk_.Reveal(chat);
            desk_.KeyboardFocus().Take(chat, "line");
            chatOpening_ = true;
        }
    }
    if (!menu && !editing && IsKeyPressed(KEY_F1))  // account is on the server — credit via command
    {
        SendAction(Proto::Act::DebugMoney{});
    }
    if (flashTimer_ > 0.0f)
        flashTimer_ -= dt;

    // A movement key held through a prompt must come up before the ship responds.
    bool typing =
        menu || editing || desk_.KeyboardTaken() ||
        (settingsTab_ == 3 && desk_.Owns(WIN_SETTINGS) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT));
    if (!typing && !bench_ && !hudHidden_)
    {
        // Naming can take focus on the same frame as the first letter.
        HandleMapKeys();
        typing = desk_.KeyboardTaken();
    }
    for (auto it = mutedMotion_.begin(); it != mutedMotion_.end();)
        if (!IsKeyDown(*it) || IsKeyPressed(*it))
            it = mutedMotion_.erase(it);
        else
            ++it;
    if (typing)
        for (int original : { KEY_W, KEY_A, KEY_S, KEY_D, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT })
        {
            // Confirming defaults at draw time can change which key will move us.
            if (restoreKeys_ && IsKeyDown(original))
                mutedMotion_.insert(original);
            const int key = bindings_.Key(original);
            if (IsKeyDown(key))
                mutedMotion_.insert(key);
        }
    if (holdingFire_ &&
        (typing || mode_ != GameMode::Flying || !IsKeyDown(bindings_.Key(KEY_SPACE))))
    {
        SendAction(Proto::Act::Module{ 0, 1, 0, false });
        holdingFire_ = false;
    }

    // Keep sending numbered ticks and receiving snapshots. Drop held axes and any
    // unsent one-shot input, without cancelling orders already on the server.
    if (menu)
    {
        cmd_ = {};
        cmd_.targetId = selected_ ? selected_->GetId() : 0;
        return;
    }

    // Input (edge triggers, UI, clicks) — once per frame. Continuous ship
    // control is also set here and read on every simulation step.
    if (bench_)
    {
        // no input: the bench is the same frames on every run
    }
    else if (mode_ == GameMode::Flying)
        HandleInput(dt, typing);
    else
        HandleDockedInput(typing);
}

void Game::PlayScriptedClicks()
{
    // raylib's own event numbers (AutomationEventType, private to rcore.c in 5.5).
    constexpr unsigned int MOUSE_UP = 5, MOUSE_DOWN = 6, MOUSE_AT = 7;
    for (const ScriptedClick& c : clicks_)
    {
        AutomationEvent e{};
        // Over the place two frames early, so whatever is under it is under the cursor
        // before the press; down on the frame, up on the next.
        if (frameIndex_ >= c.frame - 2 && frameIndex_ <= c.frame + 1)
        {
            e.type = MOUSE_AT;
            e.params[0] = (int)c.x;
            e.params[1] = (int)c.y;
            PlayAutomationEvent(e);
        }
        e.params[0] = c.button;
        if (frameIndex_ == c.frame)
        {
            e.type = MOUSE_DOWN;
            PlayAutomationEvent(e);
            TraceLog(LOG_INFO, "Scripted click at %.0f, %.0f (frame %d)", c.x, c.y, c.frame);
        }
        else if (frameIndex_ == c.frame + 1)
        {
            e.type = MOUSE_UP;
            PlayAutomationEvent(e);
        }
    }
    for (const ScriptedDrag& d : drags_)  // --drag (#472)
    {
        // Over the first point two frames early, down on the frame, then pulled across in
        // eight steps, and held at the second point until it is let go.
        constexpr int STEPS = 8;
        const int     k = frameIndex_ - d.frame;
        if (k < -2 || (d.release > 0 && frameIndex_ > d.release))
            continue;
        const float     u = std::clamp((float)k / STEPS, 0.0f, 1.0f);
        AutomationEvent e{};
        e.type = MOUSE_AT;
        e.params[0] = (int)(d.from.x + (d.to.x - d.from.x) * u);
        e.params[1] = (int)(d.from.y + (d.to.y - d.from.y) * u);
        PlayAutomationEvent(e);
        e = AutomationEvent{};
        e.params[0] = MOUSE_BUTTON_LEFT;
        if (k == 0)
        {
            e.type = MOUSE_DOWN;
            PlayAutomationEvent(e);
        }
        else if (frameIndex_ == d.release)
        {
            e.type = MOUSE_UP;
            PlayAutomationEvent(e);
        }
    }
    for (const ScriptedSay& s : says_)  // --say (#347)
        if (frameIndex_ == s.frame)
            SendChat(s.text);
    for (const ScriptedSay& s : flashesAt_)  // --flash (#649)
        if (frameIndex_ == s.frame)
            FlashMessage(s.text);
    for (int f : scans_)  // --scan (#346)
        if (frameIndex_ == f)
            SendAction(Proto::Act::Scan{});
    for (int f : locksAt_)  // --lock (#619): the key L's own function
        if (frameIndex_ == f)
            LockSelected();
    for (int f : unlocksAt_)
        if (frameIndex_ == f)
            UnlockSelected();
    for (int f : selectFieldsAt_)  // --select-field (#617)
        if (frameIndex_ == f)
        {
            Entity* best = nullptr;
            float   bestD = 0.0f;
            for (auto& e : clientWorld_)
            {
                if (e->GetKind() != EntityKind::Field || e->GetArchetype() == nullptr ||
                    e->GetArchetype()->phase.empty())
                    continue;
                const float d = Vector2Distance(e->GetPosition(), playerShip_->GetPosition());
                if (best == nullptr || d < bestD)
                {
                    best = e.get();
                    bestD = d;
                }
            }
            if (best != nullptr)
                selected_ = best;
        }
    for (int f : mineFieldsAt_)  // --mine-field (#617)
        if (frameIndex_ == f)
        {
            Entity* best = nullptr;
            float   bestD = 0.0f;
            for (auto& e : clientWorld_)
            {
                if (e->GetKind() != EntityKind::Field || e->GetArchetype() == nullptr ||
                    e->GetArchetype()->phase.empty() || e->GetArchetype()->phase == "arriving")
                    continue;
                const float d = Vector2Distance(e->GetPosition(), playerShip_->GetPosition());
                if (best == nullptr || d < bestD)
                {
                    best = e.get();
                    bestD = d;
                }
            }
            if (best != nullptr)
            {
                selected_ = best;
                OrderHold((int)HoldMode::Follow, best->GetId(), 600.0f);
                if (!snapshot_.player.mining)
                    cmd_.toggleMining = true;
            }
        }
    for (int f : firesAt_)  // --fire: the key F's own steps
        if (frameIndex_ == f)
            SetWeapons(!weaponOn_);
    frameIndex_++;
}

double Game::WorldNow()
{
    return bench_ ? BenchTime() : worldClock_.Now(GetTime());
}

void Game::MeasurePerf(int frames)
{
    perfTotal_ = perfFrames_ = frames > 1 ? frames : 2;
    Render::Perf::Enable(true);
    // Uncapped: a frame that waits for the next sixtieth of a second measures the wait.
    SetTargetFPS(0);
}

// The last second's averages, in the corner, over everything and never treated.
void Game::DrawPerfOverlay()
{
    const std::string text = Render::Perf::Report(Render::Perf::Last());
    const float       x = 60.0f, y = (float)screenHeight_ - 250.0f;
    DrawRectangle((int)x - 6, (int)y - 6, 470, 236, Fade(BLACK, 0.8f));
    Ui::Text("F9  frame cost  (cpu+gpu per phase; sections are cpu)", (int)x, (int)y, 11,
             Ui::ACCENT);
    int    line = 0;
    size_t from = 0;
    while (from < text.size())
    {
        const size_t      to = text.find('\n', from);
        const std::string row =
            text.substr(from, to == std::string::npos ? std::string::npos : to - from);
        Ui::Text(row.c_str(), (int)x, (int)y + 16 + line * 14, 11, Ui::TEXT_DIM);
        line++;
        if (to == std::string::npos)
            break;
        from = to + 1;
    }
}

void Game::SetPilotName(const std::string& n, const std::string& server)
{
    reviewLayout_ = false;
    CancelKeyEdit();
    mutedMotion_.clear();
    missionOffer_ = 0;
    activeMission_ = 0;
    handInRequested_ = -1;
    missionRequestTime_ = -1.0;
    missionDetails_.clear();
    corpView_ = {};
    corpMembership_ = {};
    ResetCorpFields();
    pilotName_ = n;
    serverName_ = server;
    LoadNavigation(server);  // the map's itinerary, this server's and this pilot's (#432)
    // Next to the executable, not in data/: it is this machine's preference, not the game's.
    // Per pilot on a server, as the itinerary is (#427): one name on two servers is two
    // pilots, and a pilot's windows are what they arranged where they play. What was kept
    // under the bare name before is where a server with nothing of its own yet starts.
    if (layoutFile_)
        desk_.UseLayoutFile(std::string(GetApplicationDirectory()) + "ui_layout.json",
                            server.empty() ? n : n + "@" + server, n);
}

const Proto::LockView* Game::MyLock(int id) const
{
    for (const Proto::LockView& l : snapshot_.player.locks)
        if (l.id == id)
            return &l;
    return nullptr;
}

const Proto::LockedByView* Game::LockingMe(int id) const
{
    for (const Proto::LockedByView& l : snapshot_.player.lockedBy)
        if (l.id == id)
            return &l;
    return nullptr;
}

void Game::SetWeapons(bool on)
{
    weaponOn_ = on;  // optimistic until the next snapshot, as for the keyboard
    SendAction(Proto::Act::Fire{ on });
}

void Game::LockSelected()
{
    if (selected_ == nullptr)
        return;
    const int id = selected_->GetId();
    if (MyLock(id) == nullptr)
        SendAction(Proto::Act::Lock{ id });
    else
        SendAction(Proto::Act::SetActive{ id });  // already locked: it becomes the active one
}

void Game::UnlockSelected()
{
    const int id =
        selected_ != nullptr && MyLock(selected_->GetId()) != nullptr ? selected_->GetId() : 0;
    if (id != 0)
        SendAction(Proto::Act::Unlock{ id });
    else
        for (const Proto::LockView& l : snapshot_.player.locks)
            if (l.active)
                SendAction(Proto::Act::Unlock{ l.id });
}

float Game::ShipBracketRadius(const Entity& ship) const
{
    const float shown = Render::ShownSize(ship.GetKind(), ship.GetSize(), camera_.zoom);
    return std::max(shown * camera_.zoom + Ui::Px(3.0f), Ui::Px(7.0f));
}

const Proto::EntitySnapshot* Game::SelectedContact() const
{
    if (selected_)
        for (const auto& e : snapshot_.entities)
            if (e.id == selected_->GetId())
                return &e;
    return nullptr;
}

void Game::ShowSelection()
{
    // Leave the pilot's windows alone when the ship can carry its own readout.
    // T and Set range still open the full controls explicitly.
    if (!selected_ || DrawAimHint(false))
        return;
    desk_.Reveal(WIN_TARGET);
}

void Game::CycleTarget(int dir)
{
    // The overview's own order -- hostile first, then the nearest -- over the ships in sight.
    const std::vector<Overview::Row> rows = Overview::Build(
        snapshot_.entities, snapshot_.player.pos, Overview::Filter::Ships, Overview::Sort::Distance,
        [this](const Proto::EntitySnapshot& e)
        { return e.kind == Proto::EntityKind::Npc && HostileToPlayerFaction(e.faction); });
    if (rows.empty())
        return;
    const int selId = selected_ != nullptr ? selected_->GetId() : 0;
    int       at = -1;
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].entity->id == selId)
            at = (int)i;
    const int n = (int)rows.size();
    const int next = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + dir) % n + n) % n;
    selected_ = FindEntityById(rows[(size_t)next].entity->id);
    ShowSelection();
}

void Game::HandleInput(float dt, bool typing)
{
    (void)dt;

    if (startWarpFrames_ > 0 && --startWarpFrames_ == 0)
    {
        OrderWarp(startWarpTarget_, 500.0f);
        startWarpFrames_ = -1;
    }
    if (startSelectFrames_ > 0 && --startSelectFrames_ == 0)
    {
        // The nearest thing that is not this ship: the overview's first row.
        const std::vector<Overview::Row> rows = Overview::Build(
            snapshot_.entities, snapshot_.player.pos,
            startSelectShips_ ? Overview::Filter::Ships : Overview::Filter::All,
            Overview::Sort::Distance, [](const Proto::EntitySnapshot&) { return false; });
        for (const Overview::Row& r : rows)
            if ((selected_ = FindEntityById(r.entity->id)) != nullptr)
                break;
        if (selected_ != nullptr)
        {
            desk_.SetOpen(WIN_TARGET, true);
            if (startMenu_)
                OpenContextMenu(selected_, { screenWidth_ * 0.42f, screenHeight_ * 0.3f });
        }
        startSelectFrames_ = -1;
    }

    if (startDockFrames_ > 0 && --startDockFrames_ == 0)
        startDockFrames_ = 1;  // from here on, every frame until docked
    if (startDockFrames_ == 1)
        DriveStartDock();

    // A text field that has the keyboard -- the map's name field, the range being typed --
    // takes every key: its letters are not hotkeys and its W is not thrust (#145, #297).
    // The mouse still works; only the keys are its.
    auto key = [this, typing](int k) { return !typing && IsKeyPressed(bindings_.Key(k)); };
    auto held = [this, typing](int k)
    {
        const int physical = bindings_.Key(k);
        return !typing && IsKeyDown(physical) && !mutedMotion_.count(physical);
    };

    // The desk has chosen who the mouse belongs to (#297): a popup, a window, a screen, or
    // -- when none of them is under the cursor -- the world. The map and the sensor screen
    // cover the windows, so they take the clicks the windows would have.
    {
        Ui::MouseScope scope(desk_.Owns(WIN_CONTEXT));
        contextMenu_.Update();  // a click elsewhere closes it, and still lands there
    }
    const bool toWorld = desk_.WorldOwnsMouse();

    // Combat/mining/docking intents go into the command (applied by the simulation
    // step, accounting for warp etc.), rather than calling ship methods directly.
    if (key(KEY_X))
        cmd_.toggleStabilizer = true;

    if (key(KEY_M))
        cmd_.toggleMining = true;

    // The guns, on or off (#619): they fire only at the active lock, once it is held. Shift+F
    // stops every gun (the cycles under way finish).
    if (key(KEY_F))
    {
        const bool stop = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        SetWeapons(!stop && !weaponOn_);
    }
    // The module bar (#619 slice 3): 1-8 switch a slot, Space holds group 1 on for as long as it
    // is down. The same verb an agent sends with `module`.
    if (!typing && !IsKeyDown(KEY_LEFT_CONTROL) && !IsKeyDown(KEY_RIGHT_CONTROL))
    {
        for (int d = 0; d < 8; ++d)
            if (key(KEY_ONE + d))
                SendAction(Proto::Act::Module{ d + 1, 0, -1, false });
        if (key(KEY_SPACE))
        {
            SendAction(Proto::Act::Module{ 0, 1, 1, false });
            holdingFire_ = true;
        }
    }
    // Next ship to look at, hostile first; L commits to the one selected, Shift+L lets go.
    if (key(KEY_TAB))
        CycleTarget(IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT) ? -1 : 1);
    if (key(KEY_L))
    {
        if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT))
            UnlockSelected();
        else
            LockSelected();
    }

    if (key(KEY_T) && desk_.IsOpen(WIN_SENSOR))
        LeaveSensor(true);
    else if (key(KEY_T))
    {
        const auto& layout = desk_.Layout();
        const int   h = layout.Find(WIN_TARGET);
        if (h != Ui::DeskLayout::NONE && layout.Shown(h) && !layout.Collapsed(h))
            desk_.SetOpen(WIN_TARGET, false);
        else
            desk_.Reveal(WIN_TARGET);
    }

    if (key(KEY_O))
        desk_.Toggle(WIN_OVERVIEW);

    if (key(KEY_R))
        desk_.Toggle(WIN_RADAR);

    if (key(KEY_J))
        desk_.Toggle(WIN_MISSIONS);

    if (key(KEY_I))  // the inventory (#472)
        desk_.Toggle(WIN_INVENTORY);

    if (key(KEY_P))  // the scanner (#346)
        desk_.Toggle(WIN_SCANNER);

    // The sensor screen (#123); Esc closes it too (HandleEscape).
    if (key(KEY_V))
    {
        if (desk_.IsOpen(WIN_SENSOR))
            LeaveSensor(false);
        else
            desk_.SetOpen(WIN_SENSOR, true);
    }
    // While it is open, the mouse points at cells rather than at the world behind them.
    const bool onSensor = desk_.IsOpen(WIN_SENSOR) && desk_.Owns(WIN_SENSOR);

    // Over a window, the wheel and the drag go to the window (the radar has its own).
    float wheel = GetMouseWheelMove();
    if (wheel != 0.0f && onSensor && CheckCollisionPointRec(GetMousePosition(), sensorArea_))
        sensorRange_ = Sensor::StepRange(sensorRange_, wheel > 0.0f ? -1 : 1);  // in is closer
    else if (wheel != 0.0f && toWorld)
        rig_.Zoom(wheel, GetMousePosition());

    // Middle button looks away; C comes back. Left and right are already select and the
    // context menu, and looking around is not worth taking either of them. A drag begun in
    // the world stays the world's when it passes over a window.
    if (IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE) && toWorld)
        panLast_ = GetMousePosition();
    if (IsMouseButtonDown(MOUSE_BUTTON_MIDDLE) && toWorld)
    {
        const Vector2 m = GetMousePosition();
        rig_.Pan({ m.x - panLast_.x, m.y - panLast_.y });
        panLast_ = m;
    }
    if (key(KEY_C))
        rig_.Recenter();

    // Held control axes: W — thrust, S — brake, A/D — turn. Written into the
    // command; the server applies it to the ship in the tick (Simulation::StepPlayerShip).
    cmd_.thrust = held(KEY_W) || held(KEY_UP);
    cmd_.brake = held(KEY_S) || held(KEY_DOWN);
    cmd_.turn = 0.0f;
    if (held(KEY_A) || held(KEY_LEFT))
        cmd_.turn -= 1.0f;
    if (held(KEY_D) || held(KEY_RIGHT))
        cmd_.turn += 1.0f;

    // The selection, by id: the server tells the pilot of it in full, wherever it is (#349). It
    // arms nothing -- the guns fire at a lock, which is its own verb (#619).
    cmd_.targetId = selected_ != nullptr ? selected_->GetId() : 0;

    // On the sensor screen a click picks a cell: what is in it is selected, and a right
    // click opens the same menu the world view would -- on the thing, or on the place.
    if (onSensor && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        int     id = 0;
        Vector2 at = { 0.0f, 0.0f };
        if (SensorPick(GetMousePosition(), id, at))
        {
            // A contact can leave between the displayed grid and this snapshot.
            if (Entity* contact = FindEntityById(id))
            {
                selected_ = contact;
                ShowSelection();
            }
            else if (id == 0)
                selected_ = nullptr;
        }
    }
    if (onSensor && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))
    {
        int     id = 0;
        Vector2 at = { 0.0f, 0.0f };
        if (SensorPick(GetMousePosition(), id, at))
        {
            Entity* target = FindEntityById(id);
            if (target != nullptr)
                OpenContextMenu(target);
            else if (id == 0)
                OpenContextMenuAt(at);
        }
    }

    // Both buttons pick what was drawn, including a moving ship's interpolated position.
    // The visible proxies exclude hidden objects and the pilot's own ship.
    const bool left = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    const bool right = IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
    if (toWorld && (left || right) && SystemViewReady())
    {
        const Vector2             worldMouse = GetScreenToWorld2D(GetMousePosition(), camera_);
        std::vector<Render::Item> scene;
        scene.reserve(clientWorld_.size());
        for (const auto& e : clientWorld_)
            scene.push_back(e->Describe());
        Entity* target = FindEntityById(Render::Pick(scene, worldMouse, camera_.zoom));
        if (left)
        {
            selected_ = target;
            ShowSelection();
        }
        if (right)
        {
            if (target)
                OpenContextMenu(target);
            else
                OpenContextMenuAt(worldMouse);
        }
    }

    // Nearest station within docking range; E — dock. Detection runs over the clientWorld_
    // proxies, the only world the client has. Docking itself is server-authoritative: we
    // send a Dock action and the server confirms via snapshot (see BuildClientSnapshot), so a
    // proxy being in range is a prompt, not a decision.
    nearbyStation_ = nullptr;
    {
        const auto& src = clientWorld_;
        for (auto& e : src)
        {
            if (e->GetKind() != EntityKind::Station)
                continue;
            Station* st = static_cast<Station*>(e.get());

            float dx = st->GetPosition().x - playerShip_->GetPosition().x;
            float dy = st->GetPosition().y - playerShip_->GetPosition().y;
            if (sqrtf(dx * dx + dy * dy) <= DockReach(*st))
            {
                nearbyStation_ = st;
                break;
            }
        }
        if (playerShip_->IsWarping())
            nearbyStation_ = nullptr;  // docking is unavailable while warping
        if (nearbyStation_ != nullptr && key(KEY_E))
            SendAction(Proto::Act::Dock{});
    }
}

// --dock: the nearest station, warped to if it is far and flown to if it is near, then the
// dock order every frame until the server says docked.
void Game::DriveStartDock()
{
    Station* nearest = nullptr;
    float    best = 0.0f;
    for (const auto& e : clientWorld_)
        if (e->GetKind() == EntityKind::Station)
        {
            const float d = Vector2Distance(e->GetPosition(), playerShip_->GetPosition());
            if (nearest == nullptr || d < best)
            {
                nearest = static_cast<Station*>(e.get());
                best = d;
            }
        }
    if (nearest == nullptr)
        return;
    if (best <= DockReach(*nearest))
        SendAction(Proto::Act::Dock{});
    else if (!playerShip_->IsWarping() && !playerShip_->IsAutopilotOn())
    {
        if (best > Actions::DOCK_WARP_DISTANCE)
            OrderWarp(nearest->GetPosition(), nearest->GetSize() + 60.0f);
        else
            OrderAutopilot(nearest->GetPosition(), nearest->GetSize() + 60.0f);
    }
}

// Docked, the ship takes no orders but leaving; the windows still open and close by key,
// and the menu bar opens what has been closed (#297).
void Game::HandleDockedInput(bool typing)
{
    startDockFrames_ = -1;  // --dock has done its job
    {
        // The map is open docked too, and a star's menu is this popup (#432).
        Ui::MouseScope scope(desk_.Owns(WIN_CONTEXT));
        contextMenu_.Update();
    }
    if (typing)  // a number being typed into the market is not a hotkey
        return;
    if (IsKeyPressed(bindings_.Key(KEY_J)))
        desk_.Toggle(WIN_MISSIONS);
    if (IsKeyPressed(bindings_.Key(KEY_I)))
        desk_.Toggle(WIN_INVENTORY);
}

void Game::Undock()
{
    // Undocking is server-authoritative: send the order, the server clears the dock and
    // confirms via snapshot. We leave optimistically so the response feels instant.
    SendAction(Proto::Act::Undock{});
    mode_ = GameMode::Flying;
    dockedStation_ = nullptr;
    missionsTab_ = 0;  // the board was the station's
}

// Network: combat beams from the snapshot (server computes combat). Own shot — blue, shot at the
// player — orange, others — the shooter's faction color. Ephemeral (rebuilt each frame).
const WorldLoader::SystemInfo* Game::CurrentSystemInfo() const
{
    // Which system the player is in comes from the snapshot; the client has no simulation
    // to ask. The system list itself (Universe) is the one the server sent at login (#206);
    // until it arrives this finds nothing, and callers already handle that.
    const std::string& active = snapshot_.systemId;
    for (const auto& s : universe_.systems)
        if (s.id == active)
            return &s;
    return nullptr;
}

// Whether a faction is hostile to the player: pirates always, being wanted by the faction, or a low
// reputation tier. Computed only from faction + account — works both for a snapshot (which
// only has the entity's faction) and for a live NPC.
bool Game::HostileToPlayerFaction(FactionId f) const
{
    if (f == Factions::Pirates())
        return true;
    if (player_.IsWanted(f))
        return true;
    RepTier t = Factions::TierOf(player_.GetReputation(f));
    return t == RepTier::Hostile || t == RepTier::Hated;
}

Sensor::Standing Game::ViewerStanding() const
{
    Sensor::Standing s;
    s.hostile = [this](FactionId f) { return HostileToPlayerFaction(f); };
    s.tier = [this](FactionId f) { return Factions::TierOf(player_.GetReputation(f)); };
    return s;
}

Station* Game::StationById(int id) const
{
    Entity* e = FindEntityById(id);
    if (e == nullptr || e->GetKind() != EntityKind::Station)
        return nullptr;
    return static_cast<Station*>(e);
}

void Game::FlashMessage(const std::string& msg)
{
    flashMsg_ = msg;
    flashTimer_ = 2.5f;
}

void Game::OrderAutopilot(Vector2 target, float stopDist)
{
    cmd_.navMode = 1;
    cmd_.navTarget = target;
    cmd_.navStopDist = stopDist;
}
void Game::OrderWarp(Vector2 target, float dropDist)
{
    cmd_.navMode = 2;
    cmd_.navTarget = target;
    cmd_.navStopDist = dropDist;

    // Around a star or a planet rather than through it (#160). The bend point travels in
    // the command, so the server flies the same two legs this client predicts.
    std::vector<WarpPath::Body> bodies;
    for (const auto& e : clientWorld_)
        if (e->GetKind() == EntityKind::Star || e->GetKind() == EntityKind::Planet)
            bodies.push_back({ e->GetPosition(), e->GetSize() });
    cmd_.navViaSet = WarpPath::Via(playerShip_->GetPosition(), target, bodies, cmd_.navVia);
}

// Standing hold: orbit (mode 3), keep at range (mode 4) or follow (mode 5, #298). Unlike
// Approach and Warp these
// do not finish -- they run until something releases them, which is what flying a fight or
// waiting beside a gate actually is (#157).
void Game::OrderHold(int mode, int targetId, float range)
{
    cmd_.navMode = mode;
    cmd_.navHoldId = targetId;
    cmd_.navRange = range;
}

void Game::ReleaseHold()
{
    // There is no "stop" command: a hold ends when the ship is told to do something else,
    // and an autopilot order to where it already is says exactly that.
    OrderAutopilot(playerShip_->GetPosition(), 1.0f);
}

Actions::Target Game::ActionTarget(const Entity& e) const
{
    Actions::Target t;
    t.id = e.GetId();
    t.kind = e.GetKind();
    t.pos = e.GetPosition();
    t.size = e.GetSize();
    t.name = e.GetName();
    if (const Proto::LockView* l = MyLock(t.id))  // the pilot's own lock on it (#619)
    {
        t.locked = true;
        t.active = l->active;
        t.held = l->held;
    }
    if (t.kind == EntityKind::Derelict)
        t.looted = static_cast<const Derelict&>(e).IsLooted();
    if (t.kind == EntityKind::PlayerShip)  // one's own ship, or another pilot's (#431 slice 10)
        t.mine = playerShip_ && e.GetId() == playerShip_->GetId();
    if (t.kind == EntityKind::Structure)
    {
        const Structure& s = static_cast<const Structure&>(e);
        // One's own, or one's corporation's (#468): what the server lets a member build onto.
        t.mine = OursOwner(s.GetOwner());
        const auto el = layout_.byId.find(e.GetId());
        t.abandoned = el != layout_.byId.end() && el->second.ownerName == "abandoned";
        const Archetype* built = Archetypes::Find(s.GetBuilds());
        t.armed =
            built != nullptr && built->Has(Component::Defensive) && built->weaponDamage > 0.0f;
        // A dock the server would take this pilot at (#433, #438), by the server's own rule: a
        // market's, or one of its owner's side's -- theirs, or a corporation mate's, which the
        // client knows from its corporation's view.
        const bool corpMate = !pilotName_.empty() && corpView_.Has(pilotName_) &&
                              (corpView_.Has(s.GetOwner()) || OursOwner(s.GetOwner()));
        t.dockable = s.DocksPilot(pilotName_, corpMate);
        if (const Blueprint* bp = s.GetBlueprint())
        {
            if (t.mine && !s.IsBuilding())
                t.upgrades = Actions::UpgradesOnto(bp->id, Blueprints::All());
            const double now = snapshot_.time;   // the last word from the server is near enough
            for (const auto& c : s.Refund(now))  // every tier it grew through (#438)
                t.refund += (t.refund.empty() ? "" : ", ") + std::to_string(c.second) + " " +
                            ResourceName(c.first);
        }
    }
    if (t.kind == EntityKind::Gate)
    {
        const std::string& dest = static_cast<const JumpGate&>(e).GetDestination();
        for (const auto& s : universe_.systems)
            if (s.id == dest)
                t.destinationName = s.name;
    }
    return t;
}

// Does one of the actions Actions::For offered (#297). Everything here becomes a command
// for the server, apart from Select and SetRange, which are the interface's own. Where an
// action depends on how close the ship is -- dock, jump, salvage -- the client asks the
// question it can answer (is it in reach?) and the server decides the rest.
void Game::Perform(const Actions::Action& a, int targetId, Vector2 point)
{
    using Actions::Verb;
    Entity* target = targetId != 0 ? FindEntityById(targetId) : nullptr;
    auto    distanceTo = [this](const Entity* e)
    {
        const float dx = e->GetPosition().x - playerShip_->GetPosition().x;
        const float dy = e->GetPosition().y - playerShip_->GetPosition().y;
        return sqrtf(dx * dx + dy * dy);
    };
    switch (a.verb)
    {
        case Verb::FlyHere: OrderAutopilot(point, a.distance); return;
        case Verb::WarpHere: OrderWarp(point, a.distance); return;
        case Verb::Build:
        {
            // An upgrade (#433) is offered on a structure, and goes where that is.
            const Vector2 at = target != nullptr ? target->GetPosition() : point;
            if (a.distance <= 0.0f)  // in reach: laid down now
            {
                SendAction(Proto::Act::Deploy{ a.blueprint, at, "" });
                return;
            }
            // Out of reach: a standing order the server flies and lays down on arrival (#39).
            Orders::Order order;
            order.kind = Orders::Kind::Build;
            order.point = at;
            order.targetId = target != nullptr ? target->GetId() : 0;
            order.blueprint = a.blueprint;
            SendAction(Proto::Act::GiveOrder{ order });
            return;
        }
        // The missions are the server's (M4f-2): a one-off command, and the next snapshot
        // says whether it was taken.
        case Verb::Accept:
        case Verb::HandIn:
        {
            // A second press on a changing board must not take the next offer or
            // submit a second hand-in against the same active index.
            if (MissionPending())
                return;
            missionRequestTime_ = snapshot_.time;
            if (a.verb == Verb::Accept)
                SendAction(Proto::Act::AcceptOffer{ a.mission });
            else
            {
                handInRequested_ = a.mission;
                SendAction(Proto::Act::CompleteMission{ a.mission });
            }
            return;
        }
        // The server checks the fit, prices it and charges; the snapshot brings the new
        // design back, after its definition (#279).
        case Verb::Refit:
        {
            SendAction(Proto::Act::Refit{ a.fit });
            return;
        }
        // The library is the account's: the snapshot brings it back changed (#279 step 3).
        case Verb::SaveDesign:
        case Verb::ApplyDesign:
        case Verb::RenameDesign:
        case Verb::DeleteDesign:
        {
            if (a.verb == Verb::SaveDesign)
                SendAction(Proto::Act::SaveDesign{ a.design, a.fit });
            else if (a.verb == Verb::ApplyDesign)
                SendAction(Proto::Act::ApplyDesign{ a.design });
            else if (a.verb == Verb::RenameDesign)
                SendAction(Proto::Act::RenameDesign{ a.design, a.renameTo });
            else
                SendAction(Proto::Act::DeleteDesign{ a.design });
            return;
        }
        default: break;
    }
    if (target == nullptr)
        return;  // gone since the menu opened
    switch (a.verb)
    {
        case Verb::Select:
            selected_ = target;
            ShowSelection();
            break;
        case Verb::Approach: OrderAutopilot(target->GetPosition(), a.distance); break;
        case Verb::Orbit:
        case Verb::Keep:
        case Verb::Follow: OrderHold(Actions::HoldMode(a.verb), target->GetId(), a.distance); break;
        case Verb::SetRange:
            // Any distance, not just the presets: the selected-item window's range field,
            // with the keyboard already in it.
            selected_ = target;
            holdRange_ = a.distance;
            holdRangeFor_ = target->GetId();
            desk_.Reveal(WIN_TARGET);
            desk_.KeyboardFocus().Take(WIN_TARGET, HoldRangeField());
            break;
        case Verb::Warp: OrderWarp(target->GetPosition(), a.distance); break;
        case Verb::Dock:
            // Docking is server-authoritative: in range we send the intent and the server
            // decides (including the reputation gate); out of range we approach first, which
            // is the whole point of the menu item -- the E key only works once already close.
            if (distanceTo(target) <= DockReach(*target))
                SendAction(Proto::Act::Dock{});
            else
                OrderAutopilot(target->GetPosition(), target->GetSize() + 60.0f);
            break;
        case Verb::Mine:
            OrderAutopilot(target->GetPosition(), target->GetSize() + 30.0f);
            if (!snapshot_.player.mining)  // enable mining via command
                cmd_.toggleMining = true;
            break;
        case Verb::Dismantle:
            SendAction(
                Proto::Act::Dismantle{ target->GetId() });  // the server checks reach and ownership
            break;
        case Verb::Take:  // an abandoned structure (#468): the server checks reach and leave
        {
            Proto::CorpAct act;
            act.verb = "take";
            act.value = std::to_string(target->GetId());
            SendCorpAct(act);
            break;
        }
        case Verb::Defence:  // the selected-item window holds the rules and their cost
            selected_ = target;
            desk_.SetOpen(WIN_TARGET, true);
            break;
        case Verb::Attack:
            // A menu can outlive its lock. Fire has no target id, so check again on click.
            if (const auto* lock = MyLock(targetId); !lock || !lock->active || !lock->held)
                return;
            selected_ = target;
            ShowSelection();
            SetWeapons(true);
            break;
        case Verb::Lock: SendAction(Proto::Act::Lock{ target->GetId() }); break;
        case Verb::Unlock: SendAction(Proto::Act::Unlock{ target->GetId() }); break;
        case Verb::SetActive: SendAction(Proto::Act::SetActive{ target->GetId() }); break;
        case Verb::Investigate:
            if (distanceTo(target) <= SalvageReach(*target))
                SendAction(
                    Proto::Act::Loot{ target->GetId() });  // salvage order (server will verify)
            else  // far: approach to well inside the reach, as the agent's tool does
                OrderAutopilot(target->GetPosition(),
                               (target->GetSize() + SalvageReach(*target)) * 0.5f);
            break;
        case Verb::Jump:
            if (distanceTo(target) <= target->GetSize() + 200.0f)
                SendAction(Proto::Act::Jump{ target->GetId() });  // jump order (server will verify)
            else                                                  // far — warp to the gate
                OrderWarp(target->GetPosition(), target->GetSize() + 120.0f);
            break;
        case Verb::FlyHere:
        case Verb::WarpHere:
        case Verb::Build:
        case Verb::Accept:
        case Verb::HandIn:
        case Verb::Refit:
        case Verb::SaveDesign:
        case Verb::ApplyDesign:
        case Verb::RenameDesign:
        case Verb::DeleteDesign: break;  // handled above: they need no target
    }
}

// The right-click menu on an object: every action Actions::For offers for it, the same list
// the selected-item window shows as buttons.
void Game::OpenContextMenu(Entity* target)
{
    OpenContextMenu(target, GetMousePosition());
}

void Game::OpenContextMenu(Entity* target, Vector2 at)
{
    std::vector<ContextMenu::Item> items;
    const int                      id = target->GetId();
    for (const Actions::Action& a : Actions::For(ActionTarget(*target), playerShip_->GetPosition()))
        items.push_back({ a.label, [this, a, id]() { Perform(a, id, { 0.0f, 0.0f }); } });
    // Headed with what it is about (#365): the name the overview gives it, and how far.
    std::string name = target->GetName();
    if (name.empty())
        for (const Proto::EntitySnapshot& e : snapshot_.entities)
            if (e.id == id)
                name = Overview::LabelOf(e);
    const float dist = Vector2Distance(target->GetPosition(), playerShip_->GetPosition());
    contextMenu_.Open(at, std::move(items), Actions::Heading(name, dist));
}

// The right-click menu on empty space: fly or warp there, or build something.
void Game::OpenContextMenuAt(Vector2 worldPoint)
{
    std::vector<ContextMenu::Item> items;
    const std::vector<Blueprint>   none;
    for (const Actions::Action& a :
         Actions::ForPoint(worldPoint, playerShip_->GetPosition(),
                           mode_ == GameMode::Flying ? Blueprints::All() : none))
        items.push_back({ a.label, [this, a, worldPoint]() { Perform(a, 0, worldPoint); } });
    contextMenu_.Open(
        GetMousePosition(), std::move(items),
        Actions::Heading("Open space", Vector2Distance(worldPoint, playerShip_->GetPosition())));
}

void Game::SaveTreatment()
{
    // Written when a change is let go of rather than on every slider frame: this is a
    // file, and a slider being dragged is sixty writes a second.
    std::string error;
    if (!treatment_.Save(error))
        TraceLog(LOG_WARNING, "Treatment: %s", error.c_str());
}

// The desk keeps the order (#297). Only an Esc that reaches the bottom opens
// the game menu (#432), and an Esc in the menu itself always returns to play.
void Game::HandleEscape()
{
    if (!IsKeyPressed(KEY_ESCAPE))  // a text field with the keyboard takes it (Desk::Escape)
        return;
    if (reviewLayout_ && !desk_.KeyboardTaken() && !Ui::Drag::Active())
    {
        const auto& layout = desk_.Layout();
        const int   settings = layout.Find(WIN_SETTINGS);
        if (settings != Ui::DeskLayout::NONE && layout.EscapeTarget(settings) == settings)
        {
            reviewLayout_ = false;
            return;
        }
    }
    desk_.Escape();
}

void Game::DrawGameMenu()
{
    using Entry::Symbol;
    // Keep contrast behind the text, then clear the view before the ship at centre.
    const int column = (int)(screenWidth_ * 0.30f);
    const int edge = screenWidth_ / 2;
    DrawRectangleGradientH(0, 0, column, screenHeight_, { 3, 7, 9, 245 }, { 3, 7, 9, 204 });
    DrawRectangleGradientH(column, 0, edge - column, screenHeight_, { 3, 7, 9, 204 },
                           { 3, 7, 9, 68 });
    DrawRectangleGradientH(edge, 0, screenWidth_ - edge, screenHeight_, { 3, 7, 9, 68 },
                           { 3, 7, 9, 50 });
    const int footerHeight = screenHeight_ / 7;
    DrawRectangleGradientV(0, screenHeight_ - footerHeight, screenWidth_, footerHeight,
                           { 3, 7, 9, 0 }, { 3, 7, 9, 164 });
    const bool        docked = mode_ == GameMode::Docked;
    const std::string footer = pilotName_ + "  /  " + (localHost_ ? "Local server" : serverName_);
    if (confirmExit_ != Exit::None)
    {
        const bool        quit = confirmExit_ == Exit::Quit;
        const std::string detail = localHost_ ? "Save the world and stop the local server?"
                                   : docked
                                       ? "Your ship is safely docked."
                                       : "Your ship stays in space for at least " +
                                             std::to_string(WorldRules::LINGER_SECONDS) + " s.";
        const char*       warning =
            localHost_ || docked ? "" : "It can be destroyed. Dock first to leave safely.";
        const int action = Entry::Menu(
            gameMenuRow_,
            { { "Return to game", Symbol::Back },
              { quit ? "Quit game" : "Disconnect", quit ? Symbol::Quit : Symbol::Disconnect } },
            detail, warning, footer);
        if (action == 0)
            desk_.SetOpen(WIN_SESSION, false);
        if (action == 1)
            exit_ = confirmExit_;
        return;
    }

    const std::string location =
        (docked ? "Docked  /  " : "In space  /  ") + MapSystemName(snapshot_.systemId);
    const int action =
        Entry::Menu(gameMenuRow_,
                    { { "Resume", Symbol::Next },
                      { "Settings", Symbol::Settings },
                      { "Disconnect", Symbol::Disconnect },
                      { "Quit game", Symbol::Quit } },
                    location, "The world keeps running while the menu is open.", footer);
    if (action == 0 || action == 1)
    {
        desk_.SetOpen(WIN_SESSION, false);
        if (action == 1)
            desk_.Reveal(WIN_SETTINGS);
    }
    else if (action == 2 || action == 3)
    {
        confirmExit_ = action == 2 ? Exit::Disconnect : Exit::Quit;
        gameMenuRow_ = 0;  // confirming by keyboard always starts on the safe choice
    }
}

std::string Game::NamingRefusal(const std::string& system) const
{
    for (const WorldLoader::SystemInfo& si : universe_.systems)
        if (si.id == system)
            return si.drifted ? "its region has drifted away"
                              : Names::NamingRefusal(si, pilotName_);
    return "it is not on your map";
}

void Game::BeginNaming(const std::string& system)
{
    SelectMapSystem(system);
    mapDetails_ = true;
    nameTarget_ = system;
    nameBuf_.clear();
    desk_.KeyboardFocus().Take(WIN_MAP, "name");
}

std::string Game::MapSelection() const
{
    for (const WorldLoader::SystemInfo& si : universe_.systems)
        if (si.id == mapSelected_)
            return mapSelected_;
    return snapshot_.systemId;
}

void Game::UpdateShipDrawPose()
{
    const Vector2 now = playerShip_->GetPosition();
    const float   alpha = std::fmin(1.0f, std::fmax(0.0f, simAccumulator_ / SIM_DT));
    const float   dx = now.x - shipPrevPos_.x, dy = now.y - shipPrevPos_.y;
    // A jump, an arrival or a respawn is not a movement to smooth: a step that covered more
    // than a warp could in one tick is a teleport, drawn where it ended.
    if (dx * dx + dy * dy > 10000.0f * 10000.0f)
    {
        shipDrawPos_ = now;
        shipDrawHeading_ = playerShip_->GetHeading();
        return;
    }
    shipDrawPos_ = { shipPrevPos_.x + dx * alpha, shipPrevPos_.y + dy * alpha };
    float turn = playerShip_->GetHeading() - shipPrevHeading_;
    while (turn > PI)
        turn -= 2.0f * PI;
    while (turn < -PI)
        turn += 2.0f * PI;
    shipDrawHeading_ = shipPrevHeading_ + turn * alpha;
}
