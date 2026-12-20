#include "sim/ClientSession.h"

#include "entities/Ship.h"
#include "entities/ShipType.h"

// Out of line for the same reason Simulation's destructor is: the unique_ptr<Ship>
// member needs Ship's full type where the destructor is generated.
ClientSession::~ClientSession() = default;
ClientSession::ClientSession() = default;
ClientSession::ClientSession(ClientSession&&) noexcept = default;
ClientSession& ClientSession::operator=(ClientSession&&) noexcept = default;

void ClientSession::RecordEvent(Ev::Kind kind, const std::string& text)
{
    // Keep the last stretch of history only. An agent that has fallen further behind
    // than this has lost its place regardless and needs a fresh observation, so holding
    // older entries would cost memory to serve nobody.
    constexpr size_t JOURNAL_CAP = 256;

    Ev::Event e;
    e.seq = ++nextEventSeq;
    e.kind = kind;
    e.text = text;
    journal.push_back(std::move(e));
    if (journal.size() > JOURNAL_CAP)
        journal.erase(journal.begin(), journal.begin() + (journal.size() - JOURNAL_CAP));
}

std::vector<Ev::Event> ClientSession::EventsSince(int seq) const
{
    std::vector<Ev::Event> out;
    for (const Ev::Event& e : journal)
        if (e.seq > seq)
            out.push_back(e);
    return out;
}

std::string ClientSession::DesignOf(int catalogIndex) const
{
    auto it = shipDesigns.find(catalogIndex);
    if (it != shipDesigns.end())
        return it->second;
    const std::vector<ShipType>& catalog = GetShipCatalog();
    // `catalogIndex` is a ship's key (#572); the stock design is its hull's.
    const int hull = ShipHull(catalogIndex);
    return hull >= 0 && hull < (int)catalog.size() ? catalog[(size_t)hull].stats.design
                                                   : std::string();
}

Ships::ModuleRuntime& ClientSession::Mods() const
{
    // No ship, no slots. A ship's design names its slots; the same design after a loss or a
    // refit back to it keeps its runtime, which the callers that mean a fresh ship Halt.
    const std::string design = ship ? ship->GetStats().design : std::string();
    if (design != modulesFor_ || (ship && modules_.Size() != ship->GetStats().modules.size()))
    {
        const auto it = moduleGroups.find(design);
        modules_.Reset(ship ? ship->GetStats().modules : std::vector<Ships::ModuleSpec>(),
                       it != moduleGroups.end() ? it->second : std::vector<int>());
        if (ship)  // the capacitor is the design's, and a ship starts with it full (#619 slice 4)
            modules_.SetCapacitor(ship->GetStats().energy, ship->GetStats().recharge);
        modulesFor_ = design;
    }
    return modules_;
}

int ClientSession::AmmoLeft(size_t slot) const
{
    const Ships::ModuleRuntime& mods = Mods();
    if (slot >= mods.Size() || mods.Spec(slot).ammo.empty())
        return -1;
    int          left = mods.State(slot).rounds;
    ResourceType good;
    if (ship && Goods::Find(mods.Spec(slot).ammo, good))
        left += ship->GetCargoAmount(good) * mods.Spec(slot).rounds;
    return left;
}

void ClientSession::ArmWeapons(bool on)
{
    if (ship)
        Mods().SetAllOn(Ships::ModuleKind::Weapon, on);
}

bool ClientSession::WeaponsOn() const
{
    return ship && Mods().AnyOn(Ships::ModuleKind::Weapon);
}
