#include "sim/MissionList.h"

#include "economy/Resource.h"
#include "missions/Mission.h"
#include "sim/InventoryList.h"

#include <algorithm>
#include <cstdio>

namespace MissionList
{
namespace
{
bool SameOrder(const Proto::MissionView& a, const Proto::MissionView& b)
{
    if (a.offerId || b.offerId)
        return a.offerId == b.offerId;
    return a.type == b.type && a.giverStationId == b.giverStationId &&
           a.destStationId == b.destStationId && a.planId == b.planId &&
           a.targetCount == b.targetCount && a.resource == b.resource &&
           a.rewardMoney == b.rewardMoney && a.systemId == b.systemId;
}

std::string Count(int done, int of)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d / %d", done, of);
    return buf;
}

// The station's name if this client can see it: the layout first, then the snapshot.
std::string NameHere(const Obs::View& view, int id, bool namedStationOnly = false)
{
    auto name = [namedStationOnly](const auto& entity)
    {
        if (namedStationOnly)
            return entity.kind == Proto::EntityKind::Station ? entity.name : std::string();
        return entity.name.empty() ? std::string("station") : entity.name;
    };
    if (view.layout != nullptr)
    {
        auto it = view.layout->find(id);
        if (it != view.layout->end())
            return name(it->second);
    }
    if (view.snapshot != nullptr)
        for (const Proto::EntitySnapshot& e : view.snapshot->entities)
            if (e.id == id)
                return name(e);
    return std::string();
}

// A ship in this system's snapshot, by name -- what an escort's hauler is called (#430).
std::string ShipHere(const Obs::View& view, int id)
{
    if (view.snapshot != nullptr)
        for (const Proto::EntitySnapshot& e : view.snapshot->entities)
            if (e.id == id)
                return e.name.empty() ? std::string("convoy hauler") : e.name;
    return std::string();
}

// Row::summary: the title, then the one thing that differs between two of a kind.
std::string Summary(const Obs::View& view, const Proto::MissionView& m)
{
    const std::string what =
        std::to_string(m.targetCount) + " " + ResourceName(ResourceType::FromIndex(m.resource));
    const std::string in = m.systemName.empty() ? std::string() : ", " + m.systemName;
    switch ((MissionType)m.type)
    {
        case MissionType::Bounty:
            return m.title + ": " + std::to_string(m.targetCount) + " pirates";
        case MissionType::Mining: return m.title + ": " + what;
        case MissionType::Delivery:
        {
            const std::string to = NameHere(view, m.destStationId);
            return m.title + (m.targetCount > 0 ? ": " + what : std::string()) + " to " +
                   (to.empty() ? std::string("another system") : to);
        }
        case MissionType::Supply:
        case MissionType::Contract: return m.title + ": " + what + in;
        case MissionType::Escort:
            return m.title + (m.systemName.empty() ? std::string() : " to " + m.systemName);
        case MissionType::Siege:
        case MissionType::Besiege:
            return m.title + (m.systemName.empty() ? std::string() : " in " + m.systemName);
        case MissionType::Survey:
        case MissionType::Raid: return m.title;
    }
    return m.title;
}
}  // namespace

bool ParcelFits(const Proto::PlayerView& player, const Proto::MissionView& offer)
{
    if ((MissionType)offer.type != MissionType::Delivery || offer.targetCount == 0)
        return true;
    if (offer.targetCount < 0 || offer.resource < 0 || offer.resource >= Goods::Count())
        return false;
    const ResourceType good = ResourceType::FromIndex(offer.resource);
    // Count only room this good can use, in whole units, as Simulation::AcceptMission does.
    const int room = InventoryList::Hold(player).Room(good);
    return room / Goods::Volume(good) >= offer.targetCount;
}

int FirstDelivery(const Obs::View& view)
{
    if (!view.snapshot || !view.snapshot->player.docked || !view.snapshot->missionActive.empty())
        return 0;
    const auto& player = view.snapshot->player;
    for (const auto& offer : view.snapshot->missionOffers)
        if ((MissionType)offer.type == MissionType::Delivery && offer.targetCount > 0 &&
            Offers::IsStationWork(offer.offerId) && offer.destStationId > 0 &&
            offer.destStationId != offer.giverStationId &&
            offer.destStationId != player.dockedStationId &&
            !NameHere(view, offer.destStationId, true).empty() && ParcelFits(player, offer))
            return offer.offerId;
    return 0;
}

int ActiveIndex(const Proto::Snapshot& snapshot, const Proto::MissionView& order)
{
    const auto& active = snapshot.missionActive;
    for (int i = 0; i < (int)active.size(); ++i)
        if (SameOrder(active[i], order))
            return i;
    return -1;
}

bool HandInPaid(const Proto::Snapshot& before, const Proto::Snapshot& after, int requestedIndex)
{
    if (requestedIndex < 0 || requestedIndex >= (int)before.missionActive.size())
        return false;
    const auto&  requested = before.missionActive[requestedIndex];
    const double paid = after.player.money - before.player.money;
    if (!requested.completable || requested.rewardMoney <= 0.0 || paid <= 0.0 ||
        paid + 1e-6 < requested.rewardMoney)
        return false;

    // A restored mission can lack its original offer number. Count identical orders
    // so completing one of a pair still counts, but a reshuffled list never does.
    auto same = [&](const Proto::MissionView& m) { return SameOrder(m, requested); };
    auto count = [&](const Proto::Snapshot& s)
    { return std::count_if(s.missionActive.begin(), s.missionActive.end(), same); };
    return count(after) < count(before);
}

const char* KindWord(int type)
{
    switch ((MissionType)type)
    {
        case MissionType::Bounty: return "bounty";
        case MissionType::Mining: return "mining";
        case MissionType::Delivery: return "delivery";
        case MissionType::Supply: return "supply";
        case MissionType::Escort: return "escort";
        case MissionType::Siege: return "siege";
        case MissionType::Contract: return "contract";
        case MissionType::Besiege: return "besiege";
        case MissionType::Survey: return "survey";
        case MissionType::Raid: return "raid";
    }
    return "job";
}

std::vector<Row> Build(const Obs::View& view, Board board)
{
    std::vector<Row> rows;
    if (view.snapshot == nullptr)
        return rows;
    const Proto::Snapshot&                 snap = *view.snapshot;
    const std::vector<Proto::MissionView>& list =
        board == Board::Offers ? snap.missionOffers : snap.missionActive;

    for (size_t i = 0; i < list.size(); i++)
    {
        const Proto::MissionView& m = list[i];
        Row                       r;
        r.index = (int)i;
        r.offerId = board == Board::Offers ? m.offerId : 0;
        r.title = m.title;
        r.description = m.description;
        r.summary = Summary(view, m);
        r.kind = KindWord(m.type);
        r.faction = m.faction;
        r.reward = m.rewardMoney;
        r.marketValue = m.marketValue;
        r.rep = m.rewardRep;
        // A delivery ends at its destination; everything else goes back to the station that
        // gave it -- the rule Simulation::MissionCompletableNow and Obs::MissionNeeds use.
        const bool contract = (MissionType)m.type == MissionType::Contract;
        r.handInId = (MissionType)m.type == MissionType::Delivery || contract ? m.destStationId
                                                                              : m.giverStationId;
        r.handInName = NameHere(view, r.handInId);
        r.handInHere = !r.handInName.empty();
        if (IsPlanJob((MissionType)m.type))
        {
            // The faction pays by wire: no station to fly back to. What there is to fly to is a
            // supply job's site, when it is here.
            r.job = true;
            r.where = m.systemName;
            r.due = Obs::JobDue(view, m);
            r.siteId = m.siteId;
            r.handInId = m.siteId;
            r.handInName = m.siteId != 0 ? NameHere(view, m.siteId) : std::string();
            r.handInHere = m.siteId != 0 && !r.handInName.empty();
            r.siege = IsSiegeJob((MissionType)m.type);
            r.supply = (MissionType)m.type == MissionType::Supply;
            r.siteName = m.siteName;
            r.against = m.against;
        }
        if ((MissionType)m.type == MissionType::Escort)
        {
            // An escort's is its convoy (#430): where it is now, and its hauler when it is here
            // -- what the goal's pointer and the window's buttons go to.
            r.convoy = Obs::ConvoyStatus(m, "\xe2\x86\x92");  // U+2192, in the UI's atlas
            r.rode = m.rode;
            r.siteId = 0;
            r.handInId = m.haulerId;
            r.handInName = m.haulerId != 0 ? ShipHere(view, m.haulerId) : std::string();
            r.handInHere = !r.handInName.empty();
        }
        if (contract)
        {
            // A market's contract (#343): handed in at its station, but on the clock and about
            // a system that may well be another one, like a plan's job.
            r.where = m.systemName;
            r.due = Obs::JobDue(view, m);
        }

        if (board == Board::Offers)
        {
            r.status = r.convoy.empty() ? r.kind : r.convoy;
            rows.push_back(std::move(r));
            continue;
        }

        r.ready = m.completable;
        r.needs = Obs::MissionNeeds(view, m);
        int done = 0;
        switch ((MissionType)m.type)
        {
            case MissionType::Bounty: done = m.progress; break;
            case MissionType::Mining:
                // What the hold carries is the progress: the ore is handed over at the end.
                if (m.resource >= 0 && m.resource < (int)snap.player.cargoByType.size())
                    done = snap.player.cargoByType[m.resource];
                break;
            case MissionType::Delivery:
            case MissionType::Supply:
            case MissionType::Contract:
                // What the hold carries towards the delivery, as for mining.
                if (m.resource >= 0 && m.resource < (int)snap.player.cargoByType.size())
                    done = snap.player.cargoByType[m.resource];
                break;
            case MissionType::Escort:
            case MissionType::Survey:
            case MissionType::Raid: done = m.progress; break;
            case MissionType::Siege:
            case MissionType::Besiege: done = m.progress; break;
        }
        if (r.supply || (MissionType)m.type == MissionType::Delivery)
            r.aboard = done >= m.targetCount && m.targetCount > 0;
        if ((MissionType)m.type == MissionType::Escort)
            r.status = r.convoy.empty() ? std::string("escort") : r.convoy;
        else if (r.supply && r.aboard && !r.ready)
        {
            // All aboard, but not where it is delivered (#429): not done until it is there.
            r.progress = 0.9f;
            r.status = Count(m.targetCount, m.targetCount) + " aboard";
        }
        else if ((MissionType)m.type != MissionType::Delivery && m.targetCount > 0)
        {
            done = std::min(done, m.targetCount);
            r.progress = (float)done / (float)m.targetCount;
            r.status = Count(done, m.targetCount);
        }
        else if ((MissionType)m.type == MissionType::Delivery)
            r.status = m.targetCount <= 0 ? "deliver" : r.aboard ? "aboard" : "missing";
        if (r.ready)
            r.status = "ready";
        rows.push_back(std::move(r));
    }
    return rows;
}

}  // namespace MissionList
