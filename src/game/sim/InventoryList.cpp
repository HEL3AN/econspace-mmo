#include "sim/InventoryList.h"

#include "core/Archetype.h"
#include "missions/Mission.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace InventoryList
{

int Container::Amount(ResourceType type) const
{
    const size_t i = (size_t)type.Index();
    return i < goods.size() ? std::max(0, goods[i]) : 0;
}

int Container::Used() const
{
    return Volume(goods);
}

int Container::Room() const
{
    return std::max(0, capacity - Used());
}

int Container::OreUsed() const
{
    int n = 0;
    for (ResourceType t : AllResourceTypes())
        if (Goods::Def(t).mined)
            n += Amount(t) * Goods::Volume(t);
    return n;
}

int Container::Room(ResourceType type) const
{
    int room = capacity - Used();
    if (!Goods::Def(type).mined)
        room = std::min(room, (capacity - std::max(0, ore)) - (Used() - OreUsed()));
    return std::max(0, room);
}

Container Hold(const Proto::PlayerView& p)
{
    Container hold;
    hold.id = "hold";
    hold.name = "Hold";
    hold.goods = p.cargoByType;
    hold.capacity = p.cargoCap;
    hold.ore = p.oreCap;
    return hold;
}

std::vector<Container> Reachable(const Proto::PlayerView& p)
{
    std::vector<Container> out;
    out.push_back(Hold(p));
    if (p.docked && p.hangar.capacity > 0)  // (#472)
    {
        Container h;
        h.id = "hangar";
        h.name = "Hangar";
        h.goods = p.hangar.goods;
        h.capacity = p.hangar.capacity;
        h.closed = p.hangar.owed > 0.0;
        out.push_back(h);
    }
    if (p.docked && p.storageCap > 0)
    {
        if (!p.divisions.empty())  // a corporation's storage, by what the role sees (#472)
        {
            for (const Proto::DivisionView& d : p.divisions)
            {
                Container store;
                store.id = d.id == "shared" ? "storage" : "storage:" + d.id;
                store.name = d.name;
                store.goods = d.goods;
                store.capacity = d.capacity;
                store.takeOnly = !d.canPut;
                store.putOnly = !d.canTake;
                store.pool = p.storageCap;
                store.poolUsed = p.storageUsed;
                out.push_back(store);
            }
        }
        else if (!p.storedByType.empty())
        {
            Container store;
            store.id = "storage";
            store.name = "Storage";
            store.goods = p.storedByType;
            store.capacity = p.storageCap;
            out.push_back(store);
        }
    }
    return out;
}

std::vector<Container> Reachable(const Proto::Snapshot&                    snap,
                                 const std::map<int, Proto::EntityLayout>& layout,
                                 const std::string&                        account)
{
    std::vector<Container> out = Reachable(snap.player);
    if (snap.player.docked)
        return out;
    for (const Proto::EntitySnapshot& e : snap.entities)
    {
        if (e.kind != Proto::EntityKind::Derelict || Total(e.holds) <= 0)
            continue;
        const auto l = layout.find(e.id);
        if (l == layout.end())
            continue;
        const Archetype* a = Archetypes::Find(l->second.archetype);
        if (a == nullptr || !a->Has(Component::Salvageable))
            continue;
        const float reach = e.size + a->salvageRange;
        const float dx = e.pos.x - snap.player.pos.x, dy = e.pos.y - snap.player.pos.y;
        if (dx * dx + dy * dy > reach * reach)
            continue;
        Container c;
        c.id = "can:" + std::to_string(e.id);
        c.name = l->second.name;
        c.goods = e.holds;
        const bool mine = !account.empty() && l->second.owner == account;
        c.takeOnly = !mine;
        c.capacity = mine ? std::max(CAN_UNITS, Volume(e.holds)) : Volume(e.holds);
        out.push_back(c);
    }
    return out;
}

int Volume(const std::vector<int>& goods)
{
    int n = 0;
    for (size_t i = 0; i < goods.size(); i++)
        n += std::max(0, goods[i]) * Goods::Volume(ResourceType::FromIndex((int)i));
    return n;
}

int Total(const std::vector<int>& goods)
{
    int n = 0;
    for (int g : goods)
        n += std::max(0, g);
    return n;
}

std::string Units(ResourceType type, int amount)
{
    return std::to_string(amount) + " " + ResourceName(type) + " (" +
           std::to_string(amount * Goods::Volume(type)) + " m3)";
}

std::string DescribeUnits(const std::vector<int>& goods)
{
    std::string                     out;
    const std::vector<ResourceType> types = AllResourceTypes();
    for (size_t i = 0; i < goods.size() && i < types.size(); i++)
        if (goods[i] > 0)
            out += (out.empty() ? "" : ", ") + Units(types[i], goods[i]);
    return out;
}

std::string Room(int used, int capacity)
{
    return std::to_string(used) + " / " + std::to_string(capacity) + " m3";
}

std::string HoldLine(int used, int capacity)
{
    return "Hold " + Room(used, capacity);
}

int Reserved::Of(ResourceType type) const
{
    const size_t i = (size_t)type.Index();
    return i < units.size() ? units[i] : 0;
}

std::string Reserved::Note(ResourceType type) const
{
    const size_t i = (size_t)type.Index();
    return i < notes.size() ? notes[i] : std::string();
}

int Reserved::Free(ResourceType type, int held) const
{
    return std::max(0, held - Of(type));
}

Reserved ReservedFor(const Proto::Snapshot& snap)
{
    const Proto::PlayerView& p = snap.player;
    Reserved                 r;
    const int                n = Goods::Count();
    std::vector<int>         need((size_t)n, 0);
    std::vector<std::string> by((size_t)n);
    for (const Proto::MissionView& m : snap.missionActive)
    {
        const MissionType t = (MissionType)m.type;
        if (t != MissionType::Mining && t != MissionType::Supply && t != MissionType::Contract &&
            t != MissionType::Delivery)
            continue;
        if (m.resource < 0 || m.resource >= n || m.targetCount <= 0)
            continue;
        need[(size_t)m.resource] += m.targetCount;
        by[(size_t)m.resource] += (by[(size_t)m.resource].empty() ? "" : ", ") + m.title + ": " +
                                  std::to_string(m.targetCount) + " " +
                                  ResourceName(ResourceType::FromIndex(m.resource));
    }
    r.units.assign((size_t)n, 0);
    r.notes.assign((size_t)n, std::string());
    for (int i = 0; i < n; i++)
    {
        const int held = (size_t)i < p.cargoByType.size() ? std::max(0, p.cargoByType[i]) : 0;
        r.units[(size_t)i] = std::min(need[(size_t)i], held);
        if (r.units[(size_t)i] > 0)
            r.notes[(size_t)i] =
                std::to_string(r.units[(size_t)i]) + " reserved for " + by[(size_t)i];
    }
    return r;
}

SellCheck CheckSell(const Proto::Snapshot& snap, ResourceType type, int wanted,
                    const std::string& from, bool force)
{
    SellCheck        c;
    const bool       hold = from.empty() || from == "hold";
    const auto       all = Reachable(snap.player);
    const Container* src = Find(all, hold ? "hold" : from);
    c.held = src != nullptr ? src->Amount(type) : 0;
    c.amount = std::max(0, std::min(wanted, c.held));
    if (!hold)
        return c;
    const Reserved r = ReservedFor(snap);
    c.reserved = r.Of(type);
    c.note = r.Note(type);
    if (!force && c.amount > r.Free(type, c.held))
    {
        const int free = r.Free(type, c.held);
        c.heldBack = c.amount - free;
        c.amount = free;
    }
    return c;
}

std::string BuyShortReason(const Proto::Snapshot& snap, ResourceType type, int room)
{
    const size_t i = (size_t)type.Index();
    const int    stock = i < snap.marketStock.size() ? snap.marketStock[i] : 0;
    const double ask = i < snap.marketAsk.size() ? snap.marketAsk[i] : 0.0;
    if (stock <= 0)
        return "the market has no more";
    if (room < Goods::Volume(type))
        return "no room left";
    if (snap.player.money < ask)
        return "not enough money";
    return {};
}

std::string Describe(const std::vector<int>& goods)
{
    std::string                     out;
    const std::vector<ResourceType> types = AllResourceTypes();
    for (size_t i = 0; i < goods.size() && i < types.size(); i++)
        if (goods[i] > 0)
            out +=
                (out.empty() ? "" : ", ") + std::to_string(goods[i]) + " " + ResourceName(types[i]);
    return out;
}

const Container* Find(const std::vector<Container>& all, std::string_view id)
{
    for (const Container& c : all)
        if (c.id == id)
            return &c;
    return nullptr;
}

namespace
{
bool Contains(std::string_view text, std::string_view part)
{
    if (part.empty())
        return true;
    auto low = [](char ch) { return (char)std::tolower((unsigned char)ch); };
    return std::search(text.begin(), text.end(), part.begin(), part.end(),
                       [&](char a, char b) { return low(a) == low(b); }) != text.end();
}
}  // namespace

int RowIndex(const std::vector<Row>& rows, int typeIndex)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].type.Index() == typeIndex)
            return (int)i;
    return -1;
}

std::vector<Row> Rows(const Container& c, const std::vector<float>& prices, std::string_view filter)
{
    std::vector<Row> rows;
    for (ResourceType type : AllResourceTypes())
    {
        const int n = c.Amount(type);
        if (n <= 0)
            continue;
        Row r;
        r.type = type;
        r.name = ResourceName(type);
        if (!Contains(r.name, filter))
            continue;
        r.amount = n;
        const size_t i = (size_t)type.Index();
        r.price = i < prices.size() ? std::max(0.0f, prices[i]) : 0.0f;
        r.value = (double)r.price * n;
        r.volume = Goods::Volume(type);
        r.perVolume = (double)r.price / r.volume;
        rows.push_back(r);
    }
    return rows;
}

int Movable(const Container& from, const Container& to, ResourceType type, int wanted)
{
    if (from.id == to.id || from.closed || to.closed || to.takeOnly || from.putOnly)
        return 0;
    return std::max(0,
                    std::min({ wanted, from.Amount(type), to.Room(type) / Goods::Volume(type) }));
}

int PresetAmount(Preset preset, int available)
{
    if (available <= 0)
        return 0;
    switch (preset)
    {
        case Preset::One: return 1;
        case Preset::Ten: return std::min(10, available);
        case Preset::Half: return std::max(1, available / 2);
        case Preset::All: return available;
    }
    return available;
}

}  // namespace InventoryList
