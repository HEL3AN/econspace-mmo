#pragma once

#include "render/Perf.h"
#include "sim/Protocol.h"
#include <string>
#include <vector>

// The bench (#363): a fixed scene, a fixed camera and a frozen clock, measured the same way
// on every machine.
//
// The client cannot exist without a server, so the bench is still a connected client. But what
// it draws is not the server's world: the scene is built here, from a few numbers, and put in
// place of the layout and the snapshots -- so the same frames are drawn whatever seed the
// server has, whoever else is in the system, and wherever the pilot happens to stand. The
// server is only the connection.
struct BenchScene
{
    std::string                        name;
    float                              zoom = 1.0f;
    Vector2                            focus = { 0.0f, 0.0f };   // where the camera looks
    Vector2                            player = { 0.0f, 0.0f };  // where the pilot's ship is
    std::vector<std::string>           windows;                  // opened over the defaults
    Proto::SystemLayout                layout;
    std::vector<Proto::EntitySnapshot> entities;
    std::vector<FireEvent>             fires;
    std::vector<Proto::LockView>       locks;
    std::vector<Proto::LockedByView>   lockedBy;
    int                                selected = 0;  // an id: the ring and the target window
};

namespace Bench
{
// The scenes `all` runs, in order.
const std::vector<std::string>& SceneNames();
// A scene by name; false -- there is none.
bool Build(const std::string& name, BenchScene& out);

// What a window of frames came to, as the wire carries it (Proto::PerfReport): the percentiles
// of the first `n` samples per phase. The settings and the GPU's names are the caller's.
Proto::PerfReport ReportOf(const std::vector<Render::Perf::Sample>& samples, size_t n);

// Mean, median, 95th and 99th percentile of a series (it is sorted in place).
struct Stat
{
    double mean = 0.0, p50 = 0.0, p95 = 0.0, p99 = 0.0;
};
Stat Summarise(std::vector<double>& v);
}  // namespace Bench
