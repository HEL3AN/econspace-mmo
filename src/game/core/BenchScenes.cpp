#include "core/GameBench.h"

#include "core/Faction.h"
#include "entities/NpcShip.h"
#include <algorithm>
#include <cmath>

namespace
{
// The scene's own numbers: an LCG, so a crowd is the same crowd on every machine.
struct Lcg
{
    unsigned s = 12345u;
    float    Next()  // 0..1
    {
        s = s * 1664525u + 1013904223u;
        return (float)((s >> 8) & 0xFFFF) / 65535.0f;
    }
};

// Far from any id the real server hands out, so nothing it still sends is taken for the scene's.
constexpr int FIRST_STATIC = 900000, FIRST_SHIP = 910000;
int           g_nextStatic = FIRST_STATIC;
int           g_nextShip = FIRST_SHIP;

void AddStatic(BenchScene& s, Proto::EntityKind kind, const std::string& archetype, Vector2 pos,
               float size, const std::string& name, int subType = 0)
{
    Proto::EntityLayout l;
    l.id = g_nextStatic++;
    l.kind = kind;
    l.pos = pos;
    l.size = size;
    l.name = name;
    l.archetype = archetype;
    l.subType = subType;
    l.faction = Factions::Unaffiliated();
    l.dest = "bench";
    s.layout.entities.push_back(l);
    Proto::EntitySnapshot e;
    e.id = l.id;
    e.kind = kind;
    e.pos = pos;
    e.size = size;
    e.name = name;
    e.faction = l.faction;
    s.entities.push_back(e);
}

int AddShip(BenchScene& s, NpcRole role, const char* design, Vector2 pos, float heading,
            const std::string& name, bool pilot = false)
{
    Proto::EntitySnapshot e;
    e.id = g_nextShip++;
    e.kind = pilot ? Proto::EntityKind::PlayerShip : Proto::EntityKind::Npc;
    e.pos = pos;
    e.heading = heading;
    e.size = 10.0f;
    e.role = pilot ? -1 : (int)role;
    e.design = design;
    e.name = name;
    e.faction = role == NpcRole::Pirate ? Factions::Pirates() : Factions::Unaffiliated();
    s.entities.push_back(e);
    return e.id;
}

// Every scene lies in the same system: a star far off, a planet, and what the scene adds.
void Sky(BenchScene& s, bool planet)
{
    g_nextStatic = FIRST_STATIC;
    g_nextShip = FIRST_SHIP;
    s.layout.systemId = "bench";
    s.layout.rev = 1;
    AddStatic(s, Proto::EntityKind::Star, "star.yellow", { -420000.0f, 160000.0f }, 150000.0f,
              "Bench Star", 0);
    if (planet)
        AddStatic(s, Proto::EntityKind::Planet, "planet.rocky", { -26000.0f, -9000.0f }, 15000.0f,
                  "Bench Planet", 0);
}

void Hub(BenchScene& s)
{
    AddStatic(s, Proto::EntityKind::Station, "station.trade_hub", { 0.0f, 0.0f }, 700.0f,
              "Bench Trade Hub", 0);
}

const char* const TRAFFIC[] = {
    "scout", "courier", "hauler", "miner", "cutter", "raider", "cruiser"
};
const NpcRole TRAFFIC_ROLE[] = { NpcRole::Trader, NpcRole::Trader, NpcRole::Trader, NpcRole::Miner,
                                 NpcRole::Police, NpcRole::Pirate, NpcRole::Warship };

void Crowd(BenchScene& s, int ships, float radius, int pilots)
{
    Lcg rng;
    for (int i = 0; i < ships; i++)
    {
        const int   k = i % 7;
        const float a = rng.Next() * 6.2831853f;
        const float r = radius * std::sqrt(rng.Next());
        AddShip(s, TRAFFIC_ROLE[k], TRAFFIC[k], { std::cos(a) * r, std::sin(a) * r },
                rng.Next() * 6.2831853f, std::string(TRAFFIC[k]) + " " + std::to_string(i));
    }
    for (int i = 0; i < pilots; i++)
    {
        const float a = rng.Next() * 6.2831853f;
        const float r = radius * std::sqrt(rng.Next());
        AddShip(s, NpcRole::Trader, "courier", { std::cos(a) * r, std::sin(a) * r },
                rng.Next() * 6.2831853f, "Pilot " + std::to_string(i), true);
    }
}
}  // namespace

namespace Bench
{
const std::vector<std::string>& SceneNames()
{
    static const std::vector<std::string> names = { "station", "station_far", "gate",
                                                    "battle",  "crowd",       "hud" };
    return names;
}

bool Build(const std::string& name, BenchScene& s)
{
    s = BenchScene{};
    s.name = name;
    if (name == "station" || name == "station_far")
    {
        // A trade hub at the default look. Near, it fills a good part of the screen; far, it
        // is one object among the planet, the traffic and the sky.
        Sky(s, true);
        Hub(s);
        Crowd(s, name == "station" ? 6 : 24, name == "station" ? 1500.0f : 9000.0f, 0);
        s.zoom = name == "station" ? 0.45f : 0.045f;
        s.focus = { 0.0f, 0.0f };
        s.player = { 1500.0f, 1100.0f };
    }
    else if (name == "gate")
    {
        // A jump gate and, beside it, a wormhole mouth and a roaming hole: the shader's cost
        // at the sizes a pilot meets them.
        Sky(s, false);
        AddStatic(s, Proto::EntityKind::Gate, "gate.jump", { -1500.0f, 0.0f }, 900.0f, "Gate", 0);
        AddStatic(s, Proto::EntityKind::Gate, "gate.mouth", { 1500.0f, 200.0f }, 900.0f, "Mouth",
                  0);
        AddStatic(s, Proto::EntityKind::Gate, "gate.roaming", { 0.0f, -1900.0f }, 900.0f, "Hole",
                  0);
        Crowd(s, 4, 2500.0f, 0);
        s.zoom = 0.16f;
        s.focus = { 0.0f, -600.0f };
        s.player = { 300.0f, 900.0f };
    }
    else if (name == "battle")
    {
        // A dozen ships at each other's throats around the pilot, three locks held, two on
        // them, the overview, the target and the radar open.
        Sky(s, false);
        std::vector<int> ids;
        for (int i = 0; i < 12; i++)
        {
            const float a = 0.5236f * (float)i;
            const bool  pirate = i % 2 == 0;
            ids.push_back(AddShip(s, pirate ? NpcRole::Pirate : NpcRole::Police,
                                  pirate ? "raider" : "cutter",
                                  { std::cos(a) * 520.0f, std::sin(a) * 380.0f }, a + 1.9f,
                                  (pirate ? "Raider " : "Cutter ") + std::to_string(i)));
        }
        Proto::EntitySnapshot& hurt = s.entities.back();
        hurt.hullFrac = 0.4f;
        hurt.shieldFrac = 0.2f;
        for (int i = 0; i < 12; i++)
        {
            FireEvent f;
            f.from = s.entities[s.entities.size() - 12 + (size_t)i].pos;
            f.to = s.entities[s.entities.size() - 12 + (size_t)((i + 5) % 12)].pos;
            f.shooterFaction = Factions::Pirates();
            f.fromPlayer = i == 0;
            f.targetIsPlayer = i == 3;
            f.quality = 0.4f + 0.05f * (float)i;
            s.fires.push_back(f);
        }
        for (int i = 0; i < 3; i++)
            s.locks.push_back({ ids[(size_t)i * 2], 1.0f, true, i == 0 });
        s.lockedBy.push_back({ ids[1], true });
        s.lockedBy.push_back({ ids[3], false });
        s.selected = ids[0];
        s.windows = { "target", "radar" };
        s.zoom = 1.1f;
        s.focus = { 0.0f, 0.0f };
        s.player = { 0.0f, 0.0f };
    }
    else if (name == "crowd")
    {
        // A system with traffic in it, brackets and names on all of it.
        Sky(s, true);
        Hub(s);
        Crowd(s, 160, 5200.0f, 12);
        s.zoom = 0.16f;
        s.focus = { 0.0f, 0.0f };
        s.player = { 600.0f, 400.0f };
    }
    else if (name == "hud")
    {
        // Six windows over a working scene: status, selected item, overview, radar, chat and
        // the scanner.
        Sky(s, true);
        Hub(s);
        Crowd(s, 40, 4000.0f, 4);
        s.selected = FIRST_SHIP;
        s.windows = { "target", "radar", "scanner" };
        s.zoom = 0.2f;
        s.focus = { 0.0f, 0.0f };
        s.player = { 900.0f, 600.0f };
    }
    else
        return false;
    // The ring and the target window ask for the object: it has to be one of the scene's.
    return true;
}

Stat Summarise(std::vector<double>& v)
{
    Stat st;
    if (v.empty())
        return st;
    double sum = 0.0;
    for (double x : v)
        sum += x;
    st.mean = sum / (double)v.size();
    std::sort(v.begin(), v.end());
    auto at = [&](double q)
    {
        const size_t i = (size_t)std::ceil(q * (double)v.size()) - 1;
        return v[std::min(i, v.size() - 1)];
    };
    st.p50 = at(0.5);
    st.p95 = at(0.95);
    st.p99 = at(0.99);
    return st;
}
}  // namespace Bench

Proto::PerfReport Bench::ReportOf(const std::vector<Render::Perf::Sample>& samples, size_t n)
{
    using Render::Perf::Phase;
    n = std::min(n, samples.size());
    Proto::PerfReport r;
    r.frames = (int)n;
    size_t withGpu = 0;
    for (size_t i = 0; i < n; i++)
        withGpu += samples[i].gpu ? 1 : 0;
    r.hasGpu = withGpu > 0;
    // update, world, treatment, hud, present, total
    auto pick = [](const Render::Perf::Sample& s, int phase, bool gpu)
    {
        const double* a = gpu ? s.gpuMs : s.cpuMs;
        switch (phase)
        {
            case 0: return a[(int)Phase::Update];
            case 1: return a[(int)Phase::Sky] + a[(int)Phase::World] + a[(int)Phase::Overlay];
            case 2: return a[(int)Phase::Treatment];
            case 3: return a[(int)Phase::Hud];
            case 4: return a[(int)Phase::Present];
            default:
            {
                if (!gpu)
                    return s.frameMs;
                double t = 0.0;
                for (int p = 0; p < (int)Phase::Count; p++)
                    t += s.gpuMs[p];
                return t;
            }
        }
    };
    for (int phase = 0; phase < Proto::PerfReport::PHASES; phase++)
        for (int g = 0; g < 2; g++)
        {
            std::vector<double> v;
            for (size_t i = 0; i < n; i++)
                if (g == 0 || samples[i].gpu)
                    v.push_back(pick(samples[i], phase, g == 1));
            const Bench::Stat st = Bench::Summarise(v);
            int (&dst)[Proto::PerfReport::STATS] = g == 0 ? r.cpu[phase] : r.gpu[phase];
            dst[0] = (int)std::lround(st.p50 * 100.0);
            dst[1] = (int)std::lround(st.p95 * 100.0);
            dst[2] = (int)std::lround(st.p99 * 100.0);
        }
    return r;
}
