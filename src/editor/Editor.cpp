// The editor's spine: the window, the input loop, and the system view.
//
// The rest of it lives in sibling translation units of the same class (#17):
// Editor_Palette (creating objects), Editor_Panel (editing the selected one),
// Editor_Galaxy (the map view) and Editor_Universe (mutating universe.json).

#include "Editor.h"

#include <cstdlib>

#include "core/DataDir.h"
#include "economy/Resource.h"
#include "core/World.h"
#include "render/Perf.h"
#include "render/Textures.h"
#include "ui/UiTheme.h"
#include "ui/Button.h"
#include "raymath.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using nlohmann::json;

#include "entities/Planet.h"
#include "entities/Station.h"
#include "entities/AsteroidField.h"
#include "entities/Nebula.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"

#include <fstream>

Editor::Editor()
{
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(screenWidth_, screenHeight_, "EconSpace — World Editor");
    SetWindowMinSize(960, 600);
    SetTargetFPS(60);
    // Esc is "back" in every view -- the gallery's card, the module sheet's focus -- and
    // never "quit": the window's own close button does that.
    SetExitKey(KEY_NULL);

    // The repository's source data/ when run from the build tree, so edits land in the source;
    // ECONSPACE_DATA or --data for another checkout's -- a worktree's, say -- seen through
    // this build. Found by main() (DataDir.h).
    dataDir_ = DataDir::Path();
    // The hand-written index and its systems until a pack is opened (#342 S8); packs where a
    // server looks for them.
    indexPath_ = dataDir_ + "universe.json";
    systemsDir_ = dataDir_ + "systems/";
    packsDir_ = dataDir_ + "packs/";
    Ui::LoadAssets(dataDir_);                         // the theme and the fonts it names (#297)
    if (!Factions::Load(dataDir_ + "factions.json"))  // faction properties/relations
        TraceLog(LOG_ERROR, "Factions: %s", Factions::Error().c_str());
    if (!Goods::Load(dataDir_ + "goods.json"))  // what a belt or a planet can hold
        TraceLog(LOG_ERROR, "Goods: %s", Goods::Error().c_str());
    if (!Archetypes::Load(dataDir_ + "archetypes.json"))
        TraceLog(LOG_ERROR, "Archetypes: %s", Archetypes::Error().c_str());
    universe_ = WorldLoader::LoadUniverse(dataDir_ + "universe.json");
    if (!Render::Materials::Load(dataDir_ + "materials.json"))
        TraceLog(LOG_WARNING, "Materials: %s", Render::Materials::Error().c_str());
    materials_.Load(dataDir_);  // one shader per material (#121)
    shapeBackend_.SetMaterials(&materials_);
    treatment_.Load(dataDir_);  // the pass chain and its shaders (#120)
    {
        std::ifstream uf(dataDir_ + "universe.json");
        if (uf.is_open())
        {
            universeJson_ = json::parse(uf, nullptr, false);
            if (universeJson_.is_discarded())
                universeJson_ = json::object();
        }
    }

    currentSystem_ = 0;
    for (size_t i = 0; i < universe_.systems.size(); i++)
        if (universe_.systems[i].id == universe_.startId)
        {
            currentSystem_ = (int)i;
            break;
        }

    camera_ = {};
    camera_.target = { 0.0f, 0.0f };
    camera_.offset = { screenWidth_ / 2.0f, screenHeight_ / 2.0f };
    camera_.rotation = 0.0f;
    camera_.zoom = 0.00035f;  // a whole million-unit system (#159)

    // Nothing hand-written is needed any more (#342 S2): without a universe.json the editor
    // opens the capital of the first civilisation a world of seed 1 makes.
    if (!universe_.systems.empty())
        LoadSystemAt(currentSystem_);
    else
        OpenGenerated(1, std::string());
}

Editor::~Editor()
{
    Tex::Unload();
    // Every shader and render target before the window: the members' own destructors run
    // after this body, when the GL context is gone, and a driver that minds (Mesa) crashed
    // on every exit there. Unloading twice is nothing.
    shapeBackend_.Unload();
    treatment_.Unload();
    materials_.Unload();
    Ui::UnloadAssets();
    CloseWindow();
}

void Editor::LoadSystemAt(int index)
{
    if (index < 0 || index >= (int)universe_.systems.size())
        return;
    currentSystem_ = index;
    generated_.open = false;  // a file of its own again
    selected_ = -1;
    dirty_ = false;
    activeField_.clear();
    openDropdown_.clear();

    std::string   path = systemsDir_ + universe_.systems[index].file;
    std::ifstream file(path);
    if (file.is_open())
    {
        systemJson_ = json::parse(file, nullptr, false);
        if (systemJson_.is_discarded())
            systemJson_ = json::object();
    }
    else
    {
        systemJson_ = json::object();
    }

    RebuildEntities();
}

void Editor::RebuildEntities()
{
    entities_ = WorldLoader::BuildSystem(systemJson_);

    // Handles in the same order as the entities in BuildSystem.
    handles_.clear();
    if (systemJson_.contains("star"))
        handles_.push_back({ "star", -1 });  // matches the star in BuildSystem
    // A binary's stars come next (#142). Generated systems have them; without a handle each,
    // every handle after them would point at the wrong entity.
    if (systemJson_.contains("stars") && systemJson_["stars"].is_array())
        for (int i = 0; i < (int)systemJson_["stars"].size(); i++)
            handles_.push_back({ "stars", i });
    const char* arrays[] = { "planets", "stations",  "asteroidFields",
                             "nebulae", "derelicts", "gates" };
    for (const char* key : arrays)
        if (systemJson_.contains(key))
            for (int i = 0; i < (int)systemJson_[key].size(); i++)
                handles_.push_back({ key, i });
}

int Editor::HitTest(Vector2 worldMouse) const
{
    // From the end (topmost objects) to the front; the star is not selectable.
    for (int i = (int)entities_.size() - 1; i >= 0; i--)
    {
        if (i < (int)handles_.size() &&
            (handles_[i].category == "star" || handles_[i].category == "stars"))
            continue;
        if (CheckCollisionPointCircle(worldMouse, entities_[i]->GetPosition(),
                                      entities_[i]->GetSize()))
            return i;
    }
    return -1;
}

void Editor::MoveSelected(Vector2 desiredPos)
{
    if (selected_ < 0 || selected_ >= (int)handles_.size())
        return;
    const ObjHandle& h = handles_[selected_];

    if (h.category == "planets")
    {
        // A planet is defined by its orbit: radius and angle from the system center.
        float r = sqrtf(desiredPos.x * desiredPos.x + desiredPos.y * desiredPos.y);
        float a = atan2f(desiredPos.y, desiredPos.x);
        systemJson_["planets"][h.index]["orbitRadius"] = (int)roundf(r);
        systemJson_["planets"][h.index]["angle"] = a;
    }
    else if (h.category != "star" && systemJson_[h.category][h.index].contains("orbits"))
    {
        // A satellite is moved round its planet, not across the system (#210): the drag
        // sets how far out it is and where on its circle it stands at world time zero.
        json&         o = systemJson_[h.category][h.index]["orbits"];
        const Entity* planet = PlanetEntity(o.value("planet", 0));
        if (planet == nullptr)
            return;
        const Vector2 d = Vector2Subtract(desiredPos, planet->GetPosition());
        const float   minR = planet->GetSize() + entities_[selected_]->GetSize();
        o["radius"] = (int)roundf(std::max(Vector2Length(d), minR));
        o["phase"] = atan2f(d.y, d.x);
    }
    else if (h.category != "star")
    {
        systemJson_[h.category][h.index]["pos"] =
            json::array({ (int)roundf(desiredPos.x), (int)roundf(desiredPos.y) });
    }

    dirty_ = true;
    RebuildEntities();
}

const Entity* Editor::PlanetEntity(int planetIndex) const
{
    for (size_t i = 0; i < handles_.size() && i < entities_.size(); i++)
        if (handles_[i].category == "planets" && handles_[i].index == planetIndex)
            return entities_[i].get();
    return nullptr;
}

void Editor::AttachSelectedToNearestPlanet()
{
    if (selected_ < 0 || selected_ >= (int)handles_.size())
        return;
    const ObjHandle& h = handles_[selected_];
    const Vector2    at = entities_[selected_]->GetPosition();
    int              best = -1;
    float            bestD = 0.0f;
    for (size_t i = 0; i < handles_.size(); i++)
        if (handles_[i].category == "planets")
        {
            const float d = Vector2Distance(at, entities_[i]->GetPosition());
            if (best < 0 || d < bestD)
            {
                best = handles_[i].index;
                bestD = d;
            }
        }
    if (best < 0)
        return;
    const Entity* planet = PlanetEntity(best);
    const Vector2 d = Vector2Subtract(at, planet->GetPosition());
    const float   minR = planet->GetSize() + entities_[selected_]->GetSize();
    // Speed: a slow turn, well within what the slowest ship can follow (#210).
    systemJson_[h.category][h.index]["orbits"] = { { "planet", best },
                                                   { "radius", (int)roundf(std::max(bestD, minR)) },
                                                   { "speed", 30 },
                                                   { "phase", atan2f(d.y, d.x) } };
    systemJson_[h.category][h.index].erase("pos");
    dirty_ = true;
    RebuildEntities();
}

void Editor::DetachSelected()
{
    if (selected_ < 0 || selected_ >= (int)handles_.size())
        return;
    const ObjHandle& h = handles_[selected_];
    const Vector2    at = entities_[selected_]->GetPosition();
    json&            o = systemJson_[h.category][h.index];
    o.erase("orbits");
    o["pos"] = json::array({ (int)roundf(at.x), (int)roundf(at.y) });
    dirty_ = true;
    RebuildEntities();
}

void Editor::Run()
{
    while (!WindowShouldClose())
    {
        Render::Perf::BeginFrame();
        materials_.SetPaintBudget(
            (paintBudget_ > 0.0f ? paintBudget_ : treatment_.Config().paintBudget) * 1000000.0f);
        materials_.SetBuiltBudget(
            (paintBudget_ > 0.0f ? paintBudget_ : treatment_.Config().builtBudget) * 1000000.0f);
        // The same setting as the game's, kept for the session: F6 steps through the looks.
        if (IsKeyPressed(KEY_F6))
            builtLook_ = (BuiltLookNow() + 1) % Render::BuiltLook::COUNT;
        shapeBackend_.SetBuiltLook(BuiltLookNow());
        shapeBackend_.SetGovernor(false);  // a picture or a card is not a frame budget
        screenWidth_ = GetScreenWidth();
        screenHeight_ = GetScreenHeight();
        camera_.offset = { screenWidth_ / 2.0f, screenHeight_ / 2.0f };

        HandleInput();
        if (IsKeyPressed(KEY_F2))  // shapes ↔ glyphs, the same key as in the game
            backend_ = (backend_ == &shapeBackend_) ? (Render::IBackend*)&glyphBackend_
                                                    : (Render::IBackend*)&shapeBackend_;
        if (IsKeyPressed(KEY_F3))  // the gallery, from wherever you are
            EnterGalleryMode(mode_ != Mode::Gallery);
        if (IsKeyPressed(KEY_F4))  // the survey of generated systems (#141)
            EnterSurveyMode(mode_ != Mode::Survey);
        if (IsKeyPressed(KEY_F5))  // up a level: system -> region (#237) -> galaxy (#342 S8)
            LevelUp();
        if (IsKeyPressed(KEY_F10))  // the treatment's settings, the same key as in the game
        {
            treatmentPanelOpen_ = !treatmentPanelOpen_;
            if (!treatmentPanelOpen_)
            {
                std::string error;
                if (!treatment_.Save(error))
                    TraceLog(LOG_WARNING, "Treatment: %s", error.c_str());
            }
        }

        // A shot is drawn into a texture of its own and without the screen treatment, which
        // keeps its own: the window's pixels belong to the desktop, and with the screen
        // off or covered reading them back gives nothing.
        const bool shooting = !shotPath_.empty();
        if (shooting && shotTarget_.id == 0)
            shotTarget_ = LoadRenderTexture(screenWidth_, screenHeight_);
        Render::Perf::Mark(Render::Perf::Phase::Update);
        BeginDrawing();
        if (shooting)
            BeginTextureMode(shotTarget_);
        ClearBackground(Color{ 8, 9, 14, 255 });
        // A shot leaves the treatment off unless asked (`treated`): it is usually of a shape.
        const bool chain = !shooting || shotTreated_;
        if (mode_ == Mode::Gallery)
        {
            // The cards go through the chain; everything that is a tool is drawn after it
            // and stays literal. That is the same rule the game follows with its HUD.
            if (chain)
                treatment_.Begin(screenWidth_, screenHeight_, shooting ? &shotTarget_ : nullptr);
            DrawGallery();
            Render::Perf::Mark(Render::Perf::Phase::World);
            if (chain)
                treatment_.End();
            Render::Perf::Mark(Render::Perf::Phase::Treatment);
            DrawHud();
            DrawGalleryFocusBar();
            DrawGalleryPanel();
            if (treatmentPanelOpen_)
                DrawTreatmentSettings();
        }
        else if (mode_ == Mode::Modules)
        {
            HandleModulesInput();
            if (chain)
                treatment_.Begin(screenWidth_, screenHeight_, shooting ? &shotTarget_ : nullptr);
            DrawModules(false);
            Render::Perf::Mark(Render::Perf::Phase::World);
            if (chain)
                treatment_.End();
            Render::Perf::Mark(Render::Perf::Phase::Treatment);
            DrawModules(true);
        }
        else if (mode_ == Mode::World)
        {
            DrawWorldMap();  // a map, as the region's: nothing on it goes through the treatment
            DrawHud();
            DrawWorldPanel();
        }
        else if (mode_ == Mode::Region)
        {
            // A map, not a picture: nothing on it goes through the treatment.
            DrawRegionMap();
            DrawHud();
            DrawRegionPanel();
        }
        else if (mode_ == Mode::Survey)
        {
            // The systems through the chain, the labels and flags after it, as the gallery.
            if (chain)
                treatment_.Begin(screenWidth_, screenHeight_, shooting ? &shotTarget_ : nullptr);
            DrawSurvey(false);
            Render::Perf::Mark(Render::Perf::Phase::World);
            if (chain)
                treatment_.End();
            Render::Perf::Mark(Render::Perf::Phase::Treatment);
            DrawSurvey(true);
            DrawHud();
            DrawSurveyPanel();
            if (treatmentPanelOpen_)
                DrawTreatmentSettings();
        }
        else
        {
            DrawWorld();
            Render::Perf::Mark(Render::Perf::Phase::World);
            DrawHud();
            DrawPalette();
            DrawPropertyPanel();
        }
        if (shooting)
        {
            EndTextureMode();
            if (--shotFrames_ <= 0)
            {
                Image shot = LoadImageFromTexture(shotTarget_.texture);
                ImageFlipVertical(&shot);  // a render texture is stored upside down
                // Without alpha: a translucent part writes alpha into the target, and a viewer then
                // shows dark overlays as grey blobs over a checkerboard.
                ImageFormat(&shot, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
                if (!ExportImage(shot, shotPath_.c_str()))
                    TraceLog(LOG_WARNING, "Could not write %s", shotPath_.c_str());
                UnloadImage(shot);
                UnloadRenderTexture(shotTarget_);
                EndDrawing();
                break;
            }
        }
        Render::Perf::Mark(Render::Perf::Phase::Hud);
        EndDrawing();
        Render::Perf::Mark(Render::Perf::Phase::Present);
        Render::Perf::EndFrame();
        // `perf`: the second half of the run, averaged, to stderr -- as the game's --perf.
        if (perfFrames_ >= 0)
        {
            perfFrames_--;
            if (perfFrames_ == perfTotal_ / 2)
                Render::Perf::Roll();
            if (perfFrames_ == 0)
            {
                Render::Perf::Roll();
                std::fprintf(stderr, "perf (treatment %s) %dx%d\n%s",
                             treatment_.Config().enabled && treatment_.Available() ? "on" : "off",
                             screenWidth_, screenHeight_,
                             Render::Perf::Report(Render::Perf::Last()).c_str());
                break;
            }
        }
    }
}

void Editor::MeasurePerf(int frames, bool treated)
{
    perfTotal_ = perfFrames_ = frames > 1 ? frames : 2;
    Render::Perf::Enable(true);
    SetTargetFPS(0);  // uncapped, or the frame measures the wait
    if (!treated)
        treatment_.Config().enabled = false;
}

void Editor::HandleInput()
{
    // Ctrl+S saves whatever the current view edits.
    if ((IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) && IsKeyPressed(KEY_S))
    {
        if (mode_ == Mode::Galaxy)
            SaveUniverse();
        else if (mode_ == Mode::Gallery)
            SaveArchetypes();
        else if (mode_ == Mode::System)
            SaveCurrentSystem();  // the survey writes nothing: a generated system has no file
    }
    // Ctrl+E: a generated system's pins for this seed, or for every seed (#290).
    if ((IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) && IsKeyPressed(KEY_E) &&
        mode_ == Mode::System)
        ToggleEverySeed();

    if (mode_ == Mode::Galaxy)
    {
        HandleGalaxyInput();
        return;
    }
    if (mode_ == Mode::Gallery)
    {
        HandleGalleryInput();
        return;
    }
    if (mode_ == Mode::Survey)
    {
        HandleSurveyInput();
        return;
    }
    if (mode_ == Mode::Region)
    {
        HandleRegionInput();
        return;
    }
    if (mode_ == Mode::World)
    {
        HandleWorldInput();
        return;
    }

    // Over the property panel and palette the world doesn't react (clicks go to the UI).
    bool overPanel = (selected_ >= 0) && CheckCollisionPointRec(GetMousePosition(), PanelRect());
    bool overPalette = CheckCollisionPointRec(GetMousePosition(), PaletteRect());
    bool overSave = CheckCollisionPointRec(GetMousePosition(), SaveButtonRect());
    bool overMode = CheckCollisionPointRec(GetMousePosition(), ModeButtonRect());
    bool overRegion =
        generated_.open && CheckCollisionPointRec(GetMousePosition(), RegionButtonRect());
    bool overUi = overPanel || overPalette || overSave || overMode || overRegion;

    // Cancel placement mode.
    if (!placeArchetype_.empty() &&
        (IsKeyPressed(KEY_ESCAPE) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)))
        placeArchetype_.clear();

    // Delete the selected object (not while typing into a field).
    if (IsKeyPressed(KEY_DELETE) && selected_ >= 0 && activeField_.empty())
        DeleteSelected();

    float wheel = GetMouseWheelMove();
    if (wheel != 0.0f && !overUi)
        camera_.zoom = Clamp(camera_.zoom * (1.0f + wheel * 0.12f), 0.0003f, 2.0f);

    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        activeField_.clear();  // drop field focus (FieldRow restores it on a click in the field)

    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !overUi)
    {
        Vector2 wm = GetScreenToWorld2D(GetMousePosition(), camera_);
        if (!placeArchetype_.empty())
        {
            // Placement mode: place the object at the click point (we don't reset the
            // mode — several can be placed; exit with Esc / RMB).
            AddObject(placeArchetype_, wm);
        }
        else
        {
            openDropdown_.clear();  // a click on the world closes an open dropdown
            int hit = HitTest(wm);
            if (hit >= 0)
            {
                selected_ = hit;
                objectGrabbed_ = true;
                objectDragging_ = false;
                Vector2 op = entities_[hit]->GetPosition();
                grabAnchor_ = { op.x - wm.x, op.y - wm.y };  // center offset from the grab point
                pressPos_ = GetMousePosition();
            }
            else
            {
                selected_ = -1;
                panning_ = true;
                dragLast_ = GetMousePosition();
            }
        }
    }
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT))
    {
        if (objectGrabbed_)
        {
            Vector2 m = GetMousePosition();
            if (!objectDragging_ && fabsf(m.x - pressPos_.x) + fabsf(m.y - pressPos_.y) > 4.0f)
                objectDragging_ = true;  // threshold passed — start dragging
            if (objectDragging_)
            {
                Vector2 wm = GetScreenToWorld2D(m, camera_);
                MoveSelected({ wm.x + grabAnchor_.x, wm.y + grabAnchor_.y });
            }
        }
        else if (panning_)
        {
            Vector2 m = GetMousePosition();
            camera_.target.x -= (m.x - dragLast_.x) / camera_.zoom;
            camera_.target.y -= (m.y - dragLast_.y) / camera_.zoom;
            dragLast_ = m;
        }
    }
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT))
    {
        objectGrabbed_ = false;
        objectDragging_ = false;
        panning_ = false;
    }
}

void Editor::DrawWorld()
{
    if (mode_ == Mode::Galaxy)
    {
        DrawGalaxy();
        return;
    }

    BeginMode2D(camera_);

    // Just the map boundary (we don't draw security zones/rings).
    DrawCircleLines(0, 0, World::SYSTEM_RADIUS, Fade(Ui::PANEL_BORDER, 0.5f));

    // The editor presents the world through the same backend the game does (#35), so
    // what it shows is what a player will see rather than a second drawing path that
    // drifts from it.
    //
    // Lit by the system's own star, exactly as the game lights it (#119) -- the lights
    // outlive the scene here because the placement ghost below is lit by them too.
    Render::Lighting lights;
    {
        std::vector<Render::Item> scene;
        scene.reserve(entities_.size());
        for (const auto& e : entities_)
            scene.push_back(e->Describe());
        lights = Render::LightsFrom(scene);
        Render::Present(std::move(scene), lights, camera_, *backend_);
    }

    // What a pin makes, in a generated system (#237): an object nobody edited is the
    // generator's and is not saved anywhere; one a pin changes or adds is marked, so it
    // is never a surprise which of the two is being edited.
    if (generated_.open)
        for (size_t i = 0; i < handles_.size() && i < entities_.size(); i++)
        {
            const Provenance p = ProvenanceOf(handles_[i]);
            if (p == Provenance::Generated)
                continue;
            const Vector2 at = entities_[i]->GetPosition();
            const float   r = entities_[i]->GetSize() + 4.0f / camera_.zoom;
            DrawRing(at, r, r + 2.0f / camera_.zoom, 0.0f, 360.0f, 48,
                     p == Provenance::Added ? PIN_ADDED : PIN_CHANGED);
        }

    // Highlight the selected object.
    if (selected_ >= 0 && selected_ < (int)entities_.size())
    {
        Vector2 p = entities_[selected_]->GetPosition();
        float   r = entities_[selected_]->GetSize() + 12.0f;
        DrawCircleLines(p.x, p.y, r, Ui::ACCENT);
        DrawCircleLines(p.x, p.y, r + 4.0f, Fade(Ui::ACCENT, 0.5f));
    }

    // Ghost of the object being placed, under the cursor.
    if (!placeArchetype_.empty() && !CheckCollisionPointRec(GetMousePosition(), PaletteRect()))
    {
        Vector2                 wp = GetScreenToWorld2D(GetMousePosition(), camera_);
        std::unique_ptr<Entity> ghost = MakeEntity(placeArchetype_, wp);
        if (ghost)
        {
            // Lit like the system it is about to be placed in, not like the last thing
            // drawn: the ghost is a preview of the world, so it uses the world's lights.
            Render::Present({ ghost->Describe() }, lights, camera_, *backend_);
            DrawCircleLines(wp.x, wp.y, ghost->GetSize() + 12.0f, Fade(Ui::ACCENT, 0.7f));
        }
    }

    EndMode2D();
}

Rectangle Editor::SaveButtonRect() const
{
    return { screenWidth_ / 2.0f + 11.0f, 12.0f, 140.0f, 30.0f };  // right one in the group
}

// Writes the current system back to its source JSON file (with indentation).
void Editor::SaveCurrentSystem()
{
    if (generated_.open)
    {
        SavePin();  // a generated system has no file: only its difference is written
        return;
    }
    if (universe_.systems.empty())
        return;
    std::string   path = systemsDir_ + universe_.systems[currentSystem_].file;
    std::ofstream out(path);
    if (!out.is_open())
    {
        TraceLog(LOG_WARNING, "Editor: failed to write %s", path.c_str());
        return;
    }
    out << systemJson_.dump(4) << "\n";
    out.close();
    dirty_ = false;
    TraceLog(LOG_INFO, "Editor: saved %s", path.c_str());
    CheckPack();  // a pack's system is read back with the rest of it (#342 S8)
}

// ===== Galaxy mode =========================================================
