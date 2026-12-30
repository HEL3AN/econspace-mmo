#include "core/GameBench.h"

#include "core/Faction.h"
#include "core/Game.h"
#include "core/GraphicsSettings.h"
#include "render/BuiltLook.h"
#include "render/Perf.h"
#include "ui/Theme.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>

// ---------------------------------------------------------------------------------------

#if defined(_WIN32)
// windows.h collides with raylib's names (Rectangle, CloseWindow...), so the two calls are
// declared here instead.
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess(void);
extern "C" __declspec(dllimport) int __stdcall   SetPriorityClass(void*, unsigned long);
#endif

struct Game::BenchRun
{
    std::vector<std::string> queue;  // scenes still to run, the current one first
    BenchScene               scene;
    enum class State
    {
        Connecting,
        Warm,
        Measure,
        Drain
    } state = State::Connecting;
    int                      warm = 120, measure = 300;
    int                      frame = 0;  // within the state
    int                      waited = 0;
    double                   time = 1000.0;  // the frozen world clock, seconds
    std::vector<std::string> opened;
    bool                     failed = false;
    int                      builtLook = -1;  // --builtlook: -1 the default
};

void Game::StartBench(const std::string& scene, int warm, int frames, int builtLook)
{
    bench_ = std::make_shared<BenchRun>();
    if (scene == "all")
        bench_->queue = Bench::SceneNames();
    else
        bench_->queue = { scene };
    bench_->warm = std::max(1, warm);
    bench_->measure = std::max(2, frames);
    bench_->builtLook = builtLook;
    // The machine's own settings are not what is measured: the defaults are. (Nothing here is
    // saved.)
    Ui::SetLowGraphicsSetting(false);
    Ui::SetBuiltLookSetting(builtLook);
    Ui::SetPaintBudgetSetting(0.0f);
    Ui::SetBuiltBudgetSetting(0.0f);
    Ui::SetBlurSetting(false);
    Render::Perf::Enable(true);
    SetTargetFPS(0);
#if defined(_WIN32)
    // Above normal, so a compiler running beside it moves the numbers less (not an administrator's
    // real-time class: that can starve the machine).
    SetPriorityClass(GetCurrentProcess(), 0x00008000);  // ABOVE_NORMAL_PRIORITY_CLASS
#endif
    ClearWindowState(FLAG_VSYNC_HINT);  // a frame that waits for the display measures the wait
}

bool Game::BenchActive() const
{
    return bench_ != nullptr;
}

double Game::BenchTime() const
{
    return bench_->time;
}

// Called after the frame's network pump: until the pilot is flying, nothing is measured; then
// the scene stands in for the world.
void Game::BenchWorld()
{
    BenchRun& b = *bench_;
    if (b.state == BenchRun::State::Connecting)
    {
        if (choosingStart_ || snapshot_.time <= 0.0 || mode_ != GameMode::Flying)
        {
            if (++b.waited > 60 * 40)
            {
                std::fprintf(stderr, "bench: the pilot never reached open space (docked, or no "
                                     "start chosen: pass --start random)\n");
                b.failed = true;
            }
            return;
        }
        // Begin the first scene.
        if (!Bench::Build(b.queue.front(), b.scene))
        {
            std::fprintf(stderr, "bench: no scene named %s\n", b.queue.front().c_str());
            b.failed = true;
            return;
        }
        for (const std::string& w : b.opened)
            desk_.SetOpen(w, false);
        b.opened = b.scene.windows;
        for (const std::string& w : b.opened)
            desk_.SetOpen(w, true);
        Proto::SystemLayout lay = b.scene.layout;
        ApplyLayout(lay);
        b.state = BenchRun::State::Warm;
        b.frame = 0;
    }
    snapshot_.entities = b.scene.entities;
    snapshot_.fires = b.scene.fires;
    snapshot_.player.locks = b.scene.locks;
    snapshot_.player.lockedBy = b.scene.lockedBy;
    snapshot_.player.lockMax = 4;
    snapshot_.player.docked = false;
    snapshot_.player.pos = b.scene.player;
    snapshot_.player.vel = { 0.0f, 0.0f };
}

// After the proxies are reconciled and the camera has been told where to go: the scene's
// camera, the pilot's ship, and what is selected.
void Game::BenchView()
{
    BenchRun& b = *bench_;
    if (b.state == BenchRun::State::Connecting)
        return;
    camera_.target = b.scene.focus;
    camera_.zoom = b.scene.zoom;
    playerShip_->SetPosition(b.scene.player);
    shipDrawPos_ = b.scene.player;
    shipDrawHeading_ = 0.5f;
    selected_ = b.scene.selected != 0 ? FindEntityById(b.scene.selected) : nullptr;
}

static void PutStat(nlohmann::json& j, const char* key, Bench::Stat s)
{
    auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; };
    j[key] = {
        { "mean", r(s.mean) }, { "p50", r(s.p50) }, { "p95", r(s.p95) }, { "p99", r(s.p99) }
    };
}

// One frame is over. True when the whole run is.
bool Game::BenchAfterFrame(bool drewScene)
{
    BenchRun& b = *bench_;
    if (b.failed)
        return true;
    // The first snapshot can prepare a scene while the start screen still owns
    // this frame. Only a drawn scene warms the renderer.
    if (b.state == BenchRun::State::Connecting || !drewScene)
        return false;
    b.frame++;
    if (b.state == BenchRun::State::Warm && b.frame >= b.warm)
    {
        Render::Perf::RecordSamples(true);
        b.state = BenchRun::State::Measure;
        b.frame = 0;
    }
    else if (b.state == BenchRun::State::Measure && b.frame >= b.measure)
    {
        b.state = BenchRun::State::Drain;  // the GPU's figures arrive a few frames late
        b.frame = 0;
    }
    else if (b.state == BenchRun::State::Drain && b.frame >= 8)
    {
        using Render::Perf::Phase;
        const auto&                 samples = Render::Perf::Samples();
        const size_t                n = std::min((size_t)b.measure, samples.size());
        nlohmann::json              j;
        const Render::Perf::GpuName gpu = Render::Perf::Gpu();
        j["bench"] = 1;
        j["scene"] = b.scene.name;
        j["build"] =
#ifdef NDEBUG
            "release";
#else
            "debug";
#endif
        j["gpu"] = { { "renderer", gpu.renderer },
                     { "vendor", gpu.vendor },
                     { "version", gpu.version } };
        j["resolution"] = { screenWidth_, screenHeight_ };
        const GraphicsSettings graphics = CurrentGraphics(treatment_.Config());
        j["settings"] = {
            { "builtLook", graphics.builtLook },
            { "builtLookName", Render::BuiltLook::Name(graphics.builtLook) },
            { "treatment", graphics.treatment && treatment_.Available() },
            { "theme", Ui::CurrentTheme().id },  // includes --theme and fallback after a load error
        };
        j["frames"] = n;
        j["warmup"] = b.warm;
        size_t withGpu = 0;
        for (size_t i = 0; i < n; i++)
            withGpu += samples[i].gpu ? 1 : 0;
        j["gpuFrames"] = withGpu;
        nlohmann::json cpu, gpuj;
        auto           phases = [&](const char* name, auto pick, bool hasGpu)
        {
            std::vector<double> c, g;
            for (size_t i = 0; i < n; i++)
            {
                c.push_back(pick(samples[i], false));
                if (samples[i].gpu && hasGpu)
                    g.push_back(pick(samples[i], true));
            }
            PutStat(cpu, name, Bench::Summarise(c));
            if (hasGpu)
                PutStat(gpuj, name, Bench::Summarise(g));
        };
        auto sum = [](const Render::Perf::Sample& s, bool g, std::initializer_list<Phase> ps)
        {
            double t = 0.0;
            for (Phase p : ps)
                t += g ? s.gpuMs[(int)p] : s.cpuMs[(int)p];
            return t;
        };
        phases(
            "update", [&](const Render::Perf::Sample& s, bool g)
            { return sum(s, g, { Phase::Update }); }, true);
        phases(
            "world", [&](const Render::Perf::Sample& s, bool g)
            { return sum(s, g, { Phase::Sky, Phase::World, Phase::Overlay }); }, true);
        phases(
            "treatment", [&](const Render::Perf::Sample& s, bool g)
            { return sum(s, g, { Phase::Treatment }); }, true);
        phases(
            "hud", [&](const Render::Perf::Sample& s, bool g) { return sum(s, g, { Phase::Hud }); },
            true);
        phases(
            "present", [&](const Render::Perf::Sample& s, bool g)
            { return sum(s, g, { Phase::Present }); }, true);
        // Built objects as solids are a section of the world phase, on the CPU only: the GPU
        // has no mark inside it.
        {
            std::vector<double> v;
            for (size_t i = 0; i < n; i++)
                v.push_back(samples[i].solidMs);
            PutStat(cpu, "built3d", Bench::Summarise(v));
        }
        // The work: everything but the swap, which waits for the display when the driver holds
        // it to a refresh (a control panel can force that) and is then not the game's cost.
        {
            std::vector<double> c, g;
            for (size_t i = 0; i < n; i++)
            {
                c.push_back(sum(samples[i], false,
                                { Phase::Update, Phase::Sky, Phase::World, Phase::Overlay,
                                  Phase::Treatment, Phase::Hud }));
                if (samples[i].gpu)
                    g.push_back(sum(samples[i], true,
                                    { Phase::Update, Phase::Sky, Phase::World, Phase::Overlay,
                                      Phase::Treatment, Phase::Hud }));
            }
            PutStat(cpu, "work", Bench::Summarise(c));
            PutStat(gpuj, "work", Bench::Summarise(g));
        }
        // The total: the whole frame on the CPU's clock, and on the GPU the sum of what it
        // spent between the marks.
        {
            std::vector<double> c, g;
            for (size_t i = 0; i < n; i++)
            {
                c.push_back(samples[i].frameMs);
                if (samples[i].gpu)
                {
                    double t = 0.0;
                    for (int p = 0; p < (int)Phase::Count; p++)
                        t += samples[i].gpuMs[p];
                    g.push_back(t);
                }
            }
            const Bench::Stat cs = Bench::Summarise(c);
            PutStat(cpu, "total", cs);
            PutStat(gpuj, "total", Bench::Summarise(g));
            j["fps"] = cs.mean > 0.0 ? std::round(1000.0 / cs.mean * 10.0) / 10.0 : 0.0;
        }
        j["cpuMs"] = cpu;
        j["gpuMs"] = gpuj;
        std::printf("%s\n", j.dump().c_str());
        std::fflush(stdout);

        Render::Perf::RecordSamples(false);
        b.queue.erase(b.queue.begin());
        if (b.queue.empty())
            return true;
        // The next scene, through the same door as the first.
        b.state = BenchRun::State::Connecting;
        b.waited = 0;
    }
    return false;
}

// How a window of this client's frames went, sent to the server it plays on (#363).
void Game::TelemetryAfterFrame()
{
    constexpr int    WINDOW = 600;   // frames timed
    constexpr int    DRAIN = 8;      // frames for the GPU's figures to come back
    constexpr double EVERY = 300.0;  // seconds between windows
    // Not while something else is measuring or the frame is not the player's.
    const bool busy = bench_ || perfFrames_ >= 0 || perfOverlay_ || !shotPath_.empty();
    if (busy || !Ui::SharePerfSetting() || choosingStart_ || !clientLink_)
    {
        if (telemetryState_ != 0)
        {
            Render::Perf::RecordSamples(false);
            if (!busy)
                Render::Perf::Enable(false);
        }
        telemetryState_ = 0;
        return;
    }
    if (telemetryState_ == 0)
    {
        if (GetTime() < telemetryNext_ || mode_ != GameMode::Flying)
            return;
        Render::Perf::Enable(true);
        Render::Perf::RecordSamples(true);
        telemetryState_ = 1;
        telemetryFrames_ = 0;
    }
    else if (telemetryState_ == 1)
    {
        if (++telemetryFrames_ >= WINDOW)
        {
            telemetryState_ = 2;
            telemetryFrames_ = 0;
        }
    }
    else if (++telemetryFrames_ >= DRAIN)
    {
        Proto::PerfReport           r = Bench::ReportOf(Render::Perf::Samples(), (size_t)WINDOW);
        const Render::Perf::GpuName gpu = Render::Perf::Gpu();
        r.renderer = gpu.renderer;
        r.vendor = gpu.vendor;
        r.version = gpu.version;
        r.width = screenWidth_;
        r.height = screenHeight_;
        const GraphicsSettings graphics = CurrentGraphics(treatment_.Config());
        r.builtLook = graphics.builtLook;
        r.treatment = graphics.treatment && treatment_.Available();
        r.theme = Ui::CurrentTheme().id;
        if (r.frames >= WINDOW / 2)
            clientLink_->Send(Proto::EncodePerfReport(r));
        Render::Perf::RecordSamples(false);
        Render::Perf::Enable(false);
        telemetryState_ = 0;
        telemetryNext_ = GetTime() + EVERY;
    }
}
