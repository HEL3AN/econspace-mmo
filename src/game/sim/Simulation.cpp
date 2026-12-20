// Simulation's spine: lifetime, the world RNG and the galaxy news feed.
//
// The rules themselves live in the sibling translation units of the same class (#17):
// Simulation_World, Simulation_Agents, Simulation_Player, Simulation_Orders and
// Simulation_Snapshot. Splitting the file did not split the class -- Simulation.h is
// still the one place its surface is declared.

#include "sim/Simulation.h"

#include <algorithm>

#include "core/World.h"
#include "entities/Ship.h"

// Constructor/destructor — out of line: the unique_ptr<Ship> member needs Ship's full
// type at the point where the destructor is generated (here Ship.h is already included).
Simulation::Simulation() = default;
Simulation::~Simulation() = default;

void Simulation::LoadUniverse(const std::string& path)
{
    universe_ = WorldLoader::LoadUniverse(path);
    IndexLinks();
}

int Simulation::RandRange(int lo, int hi)
{
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    if (hi <= lo)
        return lo;
    return lo + (int)(rng_ % (unsigned)(hi - lo + 1));
}

float Simulation::Rand01()
{
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return (rng_ & 0xFFFFFFu) / (float)0x1000000u;
}

void Simulation::PushEvent(const std::string& msg)
{
    Announce("news", std::nullopt, std::string(), msg);
}

std::vector<std::string> Simulation::TakeNews()
{
    std::vector<std::string> out;
    out.swap(newsOut_);
    return out;
}

std::vector<Simulation::PastNews> Simulation::RecentNews() const
{
    const WorldRules::News& rules = WorldRules::NewsRules();
    std::vector<PastNews>   out;
    const auto&             all = director_.History().Entries();
    for (auto it = all.rbegin(); it != all.rend() && (int)out.size() < rules.replayMax; ++it)
    {
        const double ago = std::max(0.0, time_ - it->time);
        if (ago > rules.replayHours * 3600.0)
            break;  // entries are in time order: everything further back is older still
        if (it->told)
            out.push_back({ it->text, ago });
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void Simulation::Announce(const std::string& kind, std::optional<FactionId> faction,
                          const std::string& system, const std::string& text)
{
    events_.push_back(text);
    if (events_.size() > 8)
        events_.erase(events_.begin());  // keep the last 8
    // ...and what a host has not yet said in chat (#647): the same line, drained once.
    newsOut_.push_back(text);
    if (newsOut_.size() > 32)
        newsOut_.erase(newsOut_.begin());
    // ...and the history keeps it, with a time and a number (#295).
    Record(kind, faction, system, text, true);
}
