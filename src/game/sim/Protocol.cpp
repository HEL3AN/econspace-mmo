#include "sim/Protocol.h"

#include "core/Archetype.h"
#include "core/Route.h"
#include "core/World.h"
#include "economy/Resource.h"
#include "entities/Derelict.h"
#include "entities/ShipType.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace
{
using nlohmann::json;

json V2(Vector2 v)
{
    return json::array({ v.x, v.y });
}

// A player-view distance is sent to a hundredth, not to the last bit of a float (#16).
// The rounding is done and kept in double: rounding a float and letting JSON widen it writes
// the float's exact value back out -- 2615.79 becomes "2615.7900390625", which is longer than
// what it replaced. Entities are integers since #349 (WireOf, below).
double Round2(float v)
{
    return std::round((double)v * 100.0) / 100.0;
}

// A number read as the type asked for, clamped to its range: casting a double that does not
// fit is undefined, and a peer chooses the double.
template <class T> T Clamped(const json& v)
{
    static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>);
    if constexpr (std::is_integral_v<T>)
    {
        if (v.is_number_integer())
        {
            // Through long long, which holds anything the wire carries for a 32-bit field;
            // an unsigned past it is as far out of range as any other.
            if (v.is_number_unsigned() &&
                v.get<unsigned long long>() >
                    (unsigned long long)std::numeric_limits<long long>::max())
                return std::numeric_limits<T>::max();
            const long long n = v.get<long long>();
            if (n < (long long)std::numeric_limits<T>::lowest())
                return std::numeric_limits<T>::lowest();
            if (n > (long long)std::numeric_limits<T>::max())
                return std::numeric_limits<T>::max();
            return (T)n;
        }
        const double d = v.get<double>();
        if (!(d > (double)std::numeric_limits<T>::lowest()))
            return std::numeric_limits<T>::lowest();
        if (!(d < (double)std::numeric_limits<T>::max()))
            return std::numeric_limits<T>::max();
        return (T)d;
    }
    else
    {
        const double top = (double)std::numeric_limits<T>::max();
        return (T)std::clamp(v.get<double>(), -top, top);
    }
}

// A field read as what it must be, or `def` when it is missing or something else. nlohmann's
// `value()` does the first and throws on the second, and an exception out of a decoder is a
// peer ending the process for everyone with one line of JSON (#341, found again by the
// fuzzers, #518).
std::vector<std::string> ShipIds(const std::vector<int>& keys)
{
    std::vector<std::string> out;
    for (int k : keys)
        out.push_back(ShipIdOf(k));
    return out;
}

template <class T> T Val(const json& j, const char* key, T def)
{
    const auto it = j.find(key);  // an end() for anything that is not an object
    if (it == j.end())
        return def;
    if constexpr (std::is_same_v<T, bool>)
        return it->is_boolean() ? it->template get<bool>() : def;
    else if constexpr (std::is_arithmetic_v<T>)
        return it->is_number() ? Clamped<T>(*it) : def;
    else
    {
        try
        {
            return it->template get<T>();
        }
        catch (const json::exception&)
        {
            return def;
        }
    }
}

Vector2 ToV2(const json& j, Vector2 def = { 0.0f, 0.0f })
{
    if (j.is_array() && j.size() >= 2 && j[0].is_number() && j[1].is_number())
        return { Clamped<float>(j[0]), Clamped<float>(j[1]) };
    return def;
}

// A faction crosses the wire by its string id, never by this process's index (#355): the
// two ends load their registries separately. An id the reader does not have reads as the
// unaffiliated faction -- permissive, like every other field.
json FacJ(FactionId f)
{
    return Factions::Id(f);
}

FactionId ToFac(const json& j)
{
    FactionId f = Factions::Unaffiliated();
    if (j.is_string())
        Factions::Find(j.get<std::string>(), f);
    return f;
}

// A value per faction, as { id: value }; out is indexed by this process's registry.
template <class T> json PerFactionJson(const std::vector<T>& v)
{
    json o = json::object();
    for (FactionId f : Factions::All())
        if ((size_t)f.Index() < v.size())
            o[Factions::Id(f)] = v[(size_t)f.Index()];
    return o;
}

template <class T> std::vector<T> ToPerFaction(const json& j)
{
    std::vector<T> out((size_t)Factions::Count(), T{});
    if (!j.is_object())
        return out;
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        FactionId f;
        if (it->is_number() && Factions::Find(it.key(), f))
            out[(size_t)f.Index()] = it->get<T>();
    }
    return out;
}

json Col(Color c)
{
    return json::array({ c.r, c.g, c.b, c.a });
}

Color ToCol(const json& j, Color def = { 255, 255, 255, 255 })
{
    if (j.is_array() && j.size() >= 4)
        return { (unsigned char)j[0], (unsigned char)j[1], (unsigned char)j[2],
                 (unsigned char)j[3] };
    return def;
}

// Every message carries the wire version alongside its type; see PROTO_VERSION.
void Stamp(json& j, const char* type)
{
    j["v"] = Proto::PROTO_VERSION;
    j["t"] = type;
}

int VersionOf(const json& j);

// Parses a message and checks the envelope. False means broken JSON, not an object, or
// written by a different protocol version -- in all three cases the caller must not
// trust the contents, because permissive per-field decoding would happily invent them.
bool OpenEnvelope(const std::string& s, json& j)
{
    j = json::parse(s, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return false;
    return VersionOf(j) == Proto::PROTO_VERSION;
}

// The type and version of a parsed message, without trusting either field to be what it
// should: `value()` throws on a field of the wrong type, and an exception out of a decoder is
// a peer ending the server for everyone with one line of JSON (#341).
int VersionOf(const json& j)
{
    const auto it = j.find("v");
    if (it == j.end() || !it->is_number_integer())
        return 0;
    // A positive number parses as unsigned; read it as that, and anything absurd as no version.
    if (it->is_number_unsigned())
    {
        const unsigned long long u = it->get<unsigned long long>();
        return u < 1000000ULL ? (int)u : 0;
    }
    const long long v = it->get<long long>();
    return v > 0 && v < 1000000 ? (int)v : 0;
}

std::string TypeOf(const json& j)
{
    const auto it = j.find("t");
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string TextOf(const json& j, const char* key)
{
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// Parses a message of one type, whatever version it carries.
bool OpenTyped(const std::string& s, const char* type, json& j)
{
    j = json::parse(s, nullptr, false);
    return !j.is_discarded() && j.is_object() && TypeOf(j) == type;
}

// One object of a system's static layer. Shared by the whole layout and by a delta, which
// describe an object the same way -- a delta's `added` is exactly what a layout sent later
// would have said.
json EntityLayoutsJson(const std::vector<Proto::EntityLayout>& v)
{
    json ents = json::array();
    for (const Proto::EntityLayout& e : v)
    {
        json ej = { { "id", e.id },
                    { "kind", (int)e.kind },
                    { "pos", V2(e.pos) },
                    { "size", e.size },
                    { "col", Col(e.color) },
                    { "name", e.name },
                    { "fac", FacJ(e.faction) },
                    { "sub", e.subType },
                    { "orbit", e.orbitRadius },
                    { "res", e.resource },
                    { "reward", e.reward },
                    { "dest", e.dest },
                    { "arch", e.archetype } };
        // Only when there is something to say: almost everything belongs to the world and
        // almost no wreck has been searched.
        if (!e.owner.empty())
            ej["own"] = e.owner;
        if (!e.ownerName.empty() && e.ownerName != e.owner)
            ej["ownn"] = e.ownerName;
        if (e.looted)
            ej["looted"] = true;
        if (!e.holds.empty())
            ej["holds"] = e.holds;
        if (e.completesAt > 0.0)
        {
            ej["start"] = e.startedAt;
            ej["done"] = e.completesAt;
        }
        if (e.expiresAt > 0.0)
            ej["exp"] = e.expiresAt;
        if (!e.blueprint.empty())
            ej["bp"] = e.blueprint;
        if (!e.grewFrom.empty())
            ej["bpFrom"] = e.grewFrom;
        if (e.damage > 0.0f)
        {
            ej["dmg"] = e.damage;
            ej["dmgAt"] = e.damagedAt;
        }
        if (!e.mends)
            ej["nomend"] = true;
        if (!e.defence.IsDefault())
            ej["def"] = DefenceJson(e.defence);
        if (e.licence != 0)
            ej["lic"] = json::array({ e.licence, e.licenceUntil });
        ents.push_back(std::move(ej));
    }
    return ents;
}

std::vector<Proto::EntityLayout> ToEntityLayouts(const json& j, const char* key)
{
    std::vector<Proto::EntityLayout> out;
    if (!j.contains(key) || !j[key].is_array())
        return out;
    for (const json& ej : j[key])
    {
        if (!ej.is_object())
            continue;
        Proto::EntityLayout e;
        e.id = Val(ej, "id", 0);
        e.kind = (Proto::EntityKind)Val(ej, "kind", 0);
        e.pos = ToV2(Val(ej, "pos", json::array()));
        e.size = Val(ej, "size", 0.0f);
        e.color = ToCol(Val(ej, "col", json::array()));
        e.name = Val(ej, "name", std::string());
        e.faction = ToFac(Val(ej, "fac", json()));
        e.subType = Val(ej, "sub", 0);
        e.orbitRadius = Val(ej, "orbit", 0.0f);
        e.resource = Val(ej, "res", -1);
        e.reward = Val(ej, "reward", 0.0);
        e.dest = Val(ej, "dest", std::string());
        e.archetype = Val(ej, "arch", std::string());
        e.owner = Val(ej, "own", std::string());
        e.ownerName = Val(ej, "ownn", e.owner);
        e.looted = Val(ej, "looted", false);
        const auto holds = ej.find("holds");
        if (holds != ej.end() && holds->is_array() && holds->size() <= (size_t)Goods::Count())
            for (const json& n : *holds)
                e.holds.push_back(n.is_number_integer() ? std::max(0, n.get<int>()) : 0);
        e.startedAt = Val(ej, "start", 0.0);
        e.completesAt = Val(ej, "done", 0.0);
        e.expiresAt = Val(ej, "exp", 0.0);
        e.blueprint = Val(ej, "bp", std::string());
        const auto from = ej.find("bpFrom");
        if (from != ej.end() && from->is_array())
            for (const json& id : *from)
                if (id.is_string())
                    e.grewFrom.push_back(id.get<std::string>());
        e.damage = Val(ej, "dmg", 0.0f);
        e.damagedAt = Val(ej, "dmgAt", 0.0);
        e.mends = !Val(ej, "nomend", false);
        if (ej.contains("def"))
            DefenceFrom(ej["def"], e.defence);  // what it cannot read leaves the default
        const auto lic = ej.find("lic");
        if (lic != ej.end() && lic->is_array() && lic->size() == 2 &&
            (*lic)[0].is_number_integer() && (*lic)[1].is_number())
        {
            e.licence = (*lic)[0].get<int>();
            e.licenceUntil = (*lic)[1].get<double>();
        }
        out.push_back(std::move(e));
    }
    return out;
}

// A licence (#431 slice 6), in the snapshot and in a corporation's view.
json LicenceJson(const Proto::LicenceView& l)
{
    json j = { { "holder", l.holder }, { "party", l.party },     { "ok", l.admitted },
               { "rent", l.rent },     { "days", l.periodDays }, { "state", l.state },
               { "until", l.until },   { "pay", l.canPay } };
    if (!l.system.empty())
        j["sys"] = l.system;
    if (!l.why.empty())
        j["why"] = l.why;
    if (!l.where.empty())
        j["where"] = l.where;
    if (l.atHolder)
        j["here"] = true;
    return j;
}

Proto::LicenceView LicenceFrom(const json& j)
{
    Proto::LicenceView l;
    l.system = Val(j, "sys", std::string());
    l.holder = Val(j, "holder", std::string());
    l.party = Val(j, "party", std::string());
    l.admitted = Val(j, "ok", false);
    l.why = Val(j, "why", std::string());
    l.rent = Val(j, "rent", 0.0);
    l.periodDays = Val(j, "days", 7.0);
    l.state = Val(j, "state", std::string("none"));
    l.until = Val(j, "until", 0.0);
    l.canPay = Val(j, "pay", false);
    l.where = Val(j, "where", std::string());
    l.atHolder = Val(j, "here", false);
    return l;
}

json MissionJson(const Proto::MissionView& m)
{
    json j = {
        { "type", m.type },        { "fac", FacJ(m.faction) },    { "title", m.title },
        { "desc", m.description }, { "giver", m.giverStationId }, { "dest", m.destStationId },
        { "res", m.resource },     { "tc", m.targetCount },       { "prog", m.progress },
        { "rm", m.rewardMoney },   { "rr", m.rewardRep },         { "done", m.completable }
    };
    if (m.offerId != 0)  // an offer's number (#425)
        j["oid"] = m.offerId;
    if (m.marketValue > 0.0)
        j["mv"] = m.marketValue;
    if (m.planId != 0 || !m.systemId.empty())  // a plan's job (#345), a contract (#343)
    {
        j["plan"] = m.planId;
        j["sys"] = m.systemId;
        j["where"] = m.systemName;
        j["dl"] = m.deadline;
        j["site"] = m.siteId;
        if (!m.siteName.empty())
            j["siteName"] = m.siteName;
        if (m.against != Factions::Unaffiliated())
            j["vs"] = FacJ(m.against);  // the other side of a siege (#407)
    }
    if (!m.convoySystemId.empty())  // an escort's convoy (#430)
        j["cv"] = { { "sys", m.convoySystemId },
                    { "where", m.convoySystemName },
                    { "next", m.convoyNextName },
                    { "go", m.convoyMoving },
                    { "h", m.haulerId },
                    { "esc", m.convoyEscortIds },
                    { "rode", m.rode } };
    return j;
}

Proto::MissionView ToMission(const json& mj)
{
    Proto::MissionView m;
    m.type = Val(mj, "type", 0);
    m.faction = ToFac(Val(mj, "fac", json()));
    m.title = Val(mj, "title", std::string());
    m.description = Val(mj, "desc", std::string());
    m.giverStationId = Val(mj, "giver", 0);
    m.destStationId = Val(mj, "dest", 0);
    m.offerId = Val(mj, "oid", 0);
    m.resource = Val(mj, "res", 0);
    m.targetCount = Val(mj, "tc", 0);
    m.progress = Val(mj, "prog", 0);
    m.rewardMoney = Val(mj, "rm", 0.0);
    m.rewardRep = Val(mj, "rr", 0.0f);
    m.marketValue = Val(mj, "mv", 0.0);
    m.completable = Val(mj, "done", false);
    m.planId = Val(mj, "plan", 0);
    m.systemId = Val(mj, "sys", std::string());
    m.systemName = Val(mj, "where", std::string());
    m.deadline = Val(mj, "dl", 0.0);
    m.siteId = Val(mj, "site", 0);
    m.siteName = Val(mj, "siteName", std::string());
    if (mj.contains("vs"))
        m.against = ToFac(mj["vs"]);
    if (mj.contains("cv") && mj["cv"].is_object())
    {
        const json& cv = mj["cv"];
        m.convoySystemId = Val(cv, "sys", std::string());
        m.convoySystemName = Val(cv, "where", std::string());
        m.convoyNextName = Val(cv, "next", std::string());
        m.convoyMoving = Val(cv, "go", false);
        m.haulerId = Val(cv, "h", 0);
        if (cv.contains("esc") && cv["esc"].is_array())
            for (const json& id : cv["esc"])
                if (id.is_number_integer())
                    m.convoyEscortIds.push_back(id.get<int>());
        m.rode = Val(cv, "rode", false);
    }
    return m;
}
}  // namespace

namespace Proto
{

std::string EncodeHello(const Hello& h)
{
    json j;
    Stamp(j, "hello");
    j["acct"] = h.account;
    j["build"] = h.build;
    j["data"] = h.data;
    if (!h.invite.empty())
        j["invite"] = h.invite;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeHello(const std::string& s, Hello& out)
{
    json j;
    if (!OpenTyped(s, "hello", j) || VersionOf(j) != PROTO_VERSION)
        return false;
    out.account = TextOf(j, "acct");
    out.build = TextOf(j, "build");
    out.invite = TextOf(j, "invite");
    if (out.invite.size() > 64)
        out.invite.resize(64);  // a code is never longer: no reason to carry what is not one
    out.data.clear();
    // Strings only: anything else in a file's place reads as missing, and so as a mismatch.
    if (const auto d = j.find("data"); d != j.end() && d->is_object())
        for (auto it = d->begin(); it != d->end(); ++it)
            out.data[it.key()] = it->is_string() ? it->get<std::string>() : std::string();
    return true;
}

std::string EncodeChallenge(const Challenge& c)
{
    json j;
    Stamp(j, "chal");
    j["nonce"] = c.nonce;
    j["salt"] = c.salt;
    j["new"] = c.isNew;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeChallenge(const std::string& s, Challenge& out)
{
    json j;
    if (!OpenTyped(s, "chal", j) || VersionOf(j) != PROTO_VERSION)
        return false;
    out.nonce = TextOf(j, "nonce");
    out.salt = TextOf(j, "salt");
    const auto isNew = j.find("new");
    out.isNew = isNew != j.end() && isNew->is_boolean() && isNew->get<bool>();
    return true;
}

std::string EncodeAuth(const Auth& a)
{
    json j;
    Stamp(j, "auth");
    j["proof"] = a.proof;
    j["stored"] = a.stored;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeAuth(const std::string& s, Auth& out)
{
    json j;
    if (!OpenTyped(s, "auth", j) || VersionOf(j) != PROTO_VERSION)
        return false;
    out.proof = TextOf(j, "proof");
    out.stored = TextOf(j, "stored");
    return true;
}

std::string EncodeBye(const Bye& b)
{
    json j;
    Stamp(j, "bye");
    j["why"] = b.reason;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

// Any version (#341): a Bye is how a server tells a client of another version that it is one,
// and a reason nobody can read is a silent disconnect again. The message has had one field
// since it was introduced, so reading it across versions guesses at nothing.
bool DecodeBye(const std::string& s, Bye& out)
{
    json j;
    if (!OpenTyped(s, "bye", j))
        return false;
    out.reason = TextOf(j, "why");
    return true;
}

std::string EncodeStarts(const Starts& s)
{
    json j;
    Stamp(j, "starts");
    json options = json::array();
    for (const StartOption& o : s.options)
        options.push_back({ { "sys", o.system },
                            { "name", o.name },
                            { "station", o.station },
                            { "owner", o.owner },
                            { "about", o.about } });
    j["options"] = std::move(options);
    j["random"] = s.randomOnly;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeStarts(const std::string& s, Starts& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "starts")
        return false;
    out = Starts{};
    const auto options = j.find("options");
    if (options != j.end() && options->is_array())
        for (const json& o : *options)
        {
            if (!o.is_object())
                continue;
            StartOption opt;
            opt.system = TextOf(o, "sys");
            opt.name = TextOf(o, "name");
            opt.station = TextOf(o, "station");
            opt.owner = TextOf(o, "owner");
            opt.about = TextOf(o, "about");
            if (!opt.system.empty())
                out.options.push_back(opt);
        }
    const auto random = j.find("random");
    out.randomOnly = random != j.end() && random->is_boolean() && random->get<bool>();
    return true;
}

std::string EncodeChooseStart(const ChooseStart& c)
{
    json j;
    Stamp(j, "start");
    j["sys"] = c.system;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeChooseStart(const std::string& s, ChooseStart& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "start")
        return false;
    out.system = TextOf(j, "sys");
    return true;
}

std::string EncodeCommand(const Command& c)
{
    // Only what differs from a command that says nothing (#341). A client sends sixty of
    // these a second and nearly every field of nearly every one is its default; the decoder
    // reads an absent field as exactly that default, so leaving it out says the same thing
    // in a quarter of the bytes. The sequence number is always there: it is what the
    // server acknowledges.
    json j;
    Stamp(j, "cmd");
    j["seq"] = c.seq;
    auto flag = [&](const char* key, bool v)
    {
        if (v)
            j[key] = true;
    };
    auto number = [&](const char* key, int v, int def)
    {
        if (v != def)
            j[key] = v;
    };
    auto point = [&](const char* key, Vector2 v)
    {
        if (v.x != 0.0f || v.y != 0.0f)
            j[key] = V2(v);
    };
    flag("thrust", c.thrust);
    if (c.turn != 0.0f)
        j["turn"] = c.turn;
    flag("brake", c.brake);
    flag("tStab", c.toggleStabilizer);
    flag("tMine", c.toggleMining);
    number("target", c.targetId, 0);
    number("navMode", c.navMode, 0);
    point("nav", c.navTarget);
    if (c.navStopDist != 0.0f)
        j["navStop"] = c.navStopDist;
    if (c.navViaSet)  // only on the one command that orders a bent warp
        j["navVia"] = V2(c.navVia);
    if (c.navHoldId != 0)
    {
        j["navHold"] = c.navHoldId;
        j["navRange"] = Round2(c.navRange);
    }
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

namespace
{
// A bundle (#473) on the wire: goods as [type, amount, from], credits, charts as systems.
json BundleJson(const Exchange::Bundle& b)
{
    json j = json::object();
    if (!b.goods.empty())
    {
        json gs = json::array();
        for (const Exchange::GoodLine& g : b.goods)
            gs.push_back(g.from.empty() ? json::array({ g.type, g.amount })
                                        : json::array({ g.type, g.amount, g.from }));
        j["goods"] = gs;
    }
    if (b.credits > 0)
        j["cr"] = b.credits;
    if (!b.charts.empty())
        j["charts"] = b.charts;
    if (!b.ships.empty())
        j["ships"] = b.ships;
    if (!b.structures.empty())
        j["structs"] = b.structures;
    return j;
}

// A ship or a structure in a bundle, as described (#473 slice 5).
json OffersJson(const std::vector<Proto::OfferView>& v)
{
    json out = json::array();
    for (const Proto::OfferView& o : v)
    {
        json j = { { "k", o.kind }, { "ref", o.ref }, { "t", o.title }, { "l", o.lines } };
        if (!o.problem.empty())
            j["p"] = o.problem;
        out.push_back(std::move(j));
    }
    return out;
}

std::vector<Proto::OfferView> ReadOffers(const json& j, const char* key)
{
    std::vector<Proto::OfferView> out;
    const auto                    it = j.find(key);
    if (it == j.end() || !it->is_array())
        return out;
    for (const json& o : *it)
    {
        if (!o.is_object())
            continue;
        Proto::OfferView v;
        v.kind = o.value("k", std::string());
        v.ref = o.value("ref", std::string());
        v.title = o.value("t", std::string());
        v.lines = o.value("l", std::vector<std::string>{});
        v.problem = o.value("p", std::string());
        out.push_back(std::move(v));
    }
    return out;
}

json GoodLinesJson(const std::vector<Exchange::GoodLine>& lines)
{
    json gs = json::array();
    for (const Exchange::GoodLine& g : lines)
        gs.push_back({ g.type, g.amount, g.from });
    return gs;
}

json DealJson(const Proto::DealView& d)
{
    json give = GoodLinesJson(d.give), ask = GoodLinesJson(d.ask);
    json j = { { "id", d.id },          { "by", d.issuer },       { "to", d.to },
               { "at", d.place },       { "sys", d.system },      { "here", d.here },
               { "mine", d.mine },      { "until", d.deadline },  { "give", give },
               { "ask", ask },          { "gcr", d.giveCredits }, { "acr", d.askCredits },
               { "gch", d.giveCharts }, { "fee", d.fee },         { "ok", d.canAccept } };
    if (!d.giveAssets.empty())
        j["gas"] = OffersJson(d.giveAssets);
    if (!d.why.empty())
        j["why"] = d.why;
    if (!d.note.empty())
        j["note"] = d.note;
    if (!d.kind.empty() && d.kind != "exchange")
    {
        j["kind"] = d.kind;
        j["dest"] = d.dest;
        j["col"] = d.collateral;
        j["cover"] = d.cover;
        j["val"] = d.value;
        if (!d.carrier.empty())
            j["by2"] = d.carrier;
        j["carried"] = d.carried;
        j["deliver"] = d.canDeliver;
        j["qfee"] = d.quoteFee;
        j["qh"] = d.quoteHours;
        if (!d.quoteWhy.empty())
            j["qwhy"] = d.quoteWhy;
        j["svc"] = d.canService;
    }
    return j;
}

std::vector<Exchange::GoodLine> ReadGoodLines(const json& j, const char* key)
{
    std::vector<Exchange::GoodLine> out;
    const auto                      gs = j.find(key);
    if (gs != j.end() && gs->is_array())
        for (const json& g : *gs)
            if (g.is_array() && g.size() == 3 && g[0].is_number_integer() &&
                g[1].is_number_integer() && g[2].is_string())
                out.push_back({ g[0].get<int>(), g[1].get<int>(), g[2].get<std::string>() });
    return out;
}

Proto::DealView ReadDeal(const json& j)
{
    Proto::DealView d;
    if (!j.is_object())
        return d;
    d.id = j.value("id", 0);
    d.issuer = j.value("by", std::string());
    d.to = j.value("to", std::string());
    d.place = j.value("at", std::string());
    d.system = j.value("sys", std::string());
    d.here = j.value("here", false);
    d.mine = j.value("mine", false);
    d.deadline = j.value("until", 0.0);
    d.give = ReadGoodLines(j, "give");
    d.ask = ReadGoodLines(j, "ask");
    d.giveCredits = j.value("gcr", 0LL);
    d.askCredits = j.value("acr", 0LL);
    d.giveCharts = j.value("gch", std::vector<std::string>{});
    d.giveAssets = ReadOffers(j, "gas");
    d.fee = j.value("fee", 0.0);
    d.canAccept = j.value("ok", false);
    d.why = j.value("why", std::string());
    d.note = j.value("note", std::string());
    d.kind = j.value("kind", std::string("exchange"));
    d.dest = j.value("dest", std::string());
    d.collateral = j.value("col", 0LL);
    d.cover = j.value("cover", 0.0);
    d.value = j.value("val", 0.0);
    d.carrier = j.value("by2", std::string());
    d.carried = j.value("carried", false);
    d.canDeliver = j.value("deliver", false);
    d.quoteFee = j.value("qfee", 0.0);
    d.quoteHours = j.value("qh", 0.0);
    d.quoteWhy = j.value("qwhy", std::string());
    d.canService = j.value("svc", false);
    return d;
}

json TradeSideJson(const Proto::TradeSideView& v)
{
    json charts = json::array();
    for (const Exchange::ChartLine& c : v.charts)
        charts.push_back({ c.system, c.text });
    json j = { { "name", v.name },
               { "goods", GoodLinesJson(v.goods) },
               { "cr", v.credits },
               { "charts", charts },
               { "ok", v.confirmed } };
    if (!v.assets.empty())
        j["as"] = OffersJson(v.assets);
    return j;
}

json TradeJson(const Proto::TradeView& t)
{
    json j = { { "with", t.with },
               { "ask", t.asking },
               { "rev", t.rev },
               { "fee", t.fee },
               { "inv", t.invites } };
    if (!t.with.empty())
    {
        j["mine"] = TradeSideJson(t.mine);
        j["theirs"] = TradeSideJson(t.theirs);
    }
    if (!t.problem.empty())
        j["why"] = t.problem;
    return j;
}

void ReadTradeSide(const json& j, Proto::TradeSideView& v)
{
    v = Proto::TradeSideView{};
    if (!j.is_object())
        return;
    v.name = j.value("name", std::string());
    v.credits = j.value("cr", 0LL);
    v.confirmed = j.value("ok", false);
    const auto gs = j.find("goods");
    if (gs != j.end() && gs->is_array())
        for (const json& g : *gs)
            if (g.is_array() && g.size() == 3 && g[0].is_number_integer() &&
                g[1].is_number_integer() && g[2].is_string())
                v.goods.push_back({ g[0].get<int>(), g[1].get<int>(), g[2].get<std::string>() });
    const auto cs = j.find("charts");
    if (cs != j.end() && cs->is_array())
        for (const json& c : *cs)
            if (c.is_array() && c.size() == 2 && c[0].is_string() && c[1].is_string())
                v.charts.push_back({ c[0].get<std::string>(), c[1].get<std::string>() });
    v.assets = ReadOffers(j, "as");
}

void ReadTrade(const json& j, Proto::TradeView& t)
{
    t = Proto::TradeView{};
    if (!j.is_object())
        return;
    t.with = j.value("with", std::string());
    t.asking = j.value("ask", std::string());
    t.rev = j.value("rev", 0);
    t.fee = j.value("fee", 0.0);
    t.problem = j.value("why", std::string());
    const auto inv = j.find("inv");
    if (inv != j.end() && inv->is_array())
        for (const json& n : *inv)
            if (n.is_string())
                t.invites.push_back(n.get<std::string>());
    if (j.contains("mine"))
        ReadTradeSide(j["mine"], t.mine);
    if (j.contains("theirs"))
        ReadTradeSide(j["theirs"], t.theirs);
}
}  // namespace

namespace
{
json FitJson(const std::vector<Ships::FitLine>& lines)
{
    json fit = json::array();
    for (const Ships::FitLine& l : lines)
        fit.push_back(
            { { "module", l.module }, { "in", l.in }, { "on", l.on }, { "count", l.count } });
    return fit;
}

// What an action says on the wire: its verb, and each field that is not its default.
struct ActionWriter
{
    json& j;

    void Verb(const char* v) const { j["verb"] = v; }
    void Text(const char* key, const std::string& v) const
    {
        if (!v.empty())
            j[key] = v;
    }

    void operator()(const Act::Dock&) const { Verb("dock"); }
    void operator()(const Act::Undock&) const { Verb("undock"); }
    void operator()(const Act::DebugMoney&) const { Verb("money"); }
    void operator()(const Act::NameSystem& a) const
    {
        Verb("nameSys");
        j["name"] = a.name;
        Text("sys", a.systemId);
    }
    void operator()(const Act::BuyLicence&) const { Verb("licence"); }
    void operator()(const Act::SellChart& a) const
    {
        Verb("sellChart");
        j["what"] = a.what;
    }
    void operator()(const Act::Refit& a) const
    {
        Verb("refit");
        j["fit"] = FitJson(a.lines);
    }
    void operator()(const Act::SaveDesign& a) const
    {
        Verb("saveD");
        j["name"] = a.name;
        j["fit"] = FitJson(a.lines);
    }
    void operator()(const Act::ApplyDesign& a) const
    {
        Verb("applyD");
        j["name"] = a.name;
    }
    void operator()(const Act::RenameDesign& a) const
    {
        Verb("renameD");
        j["name"] = a.name;
        j["to"] = a.to;
    }
    void operator()(const Act::DeleteDesign& a) const
    {
        Verb("deleteD");
        j["name"] = a.name;
    }
    void operator()(const Act::SetLivery& a) const
    {
        Verb("livery");
        j["livery"] = a.livery;
    }
    void operator()(const Act::Move& a) const
    {
        Verb("move");
        j["from"] = a.from;
        j["to"] = a.to;
        j["type"] = a.type;
        j["amt"] = a.amount;
    }
    void operator()(const Act::Sell& a) const
    {
        Verb("sell");
        j["type"] = a.type;
        j["amt"] = a.amount;
        Text("from", a.from);
    }
    void operator()(const Act::Buy& a) const
    {
        Verb("buy");
        j["type"] = a.type;
        j["amt"] = a.amount;
        Text("to", a.to);
    }
    void operator()(const Act::RentHangar& a) const
    {
        Verb("rent");
        j["amt"] = a.amount;
    }
    void operator()(const Act::RequestAssets&) const { Verb("assets"); }
    void operator()(const Act::Deliver& a) const
    {
        Verb("deliver");
        j["from"] = a.from;
        j["type"] = a.type;
        j["amt"] = a.amount;
    }
    void operator()(const Act::SwitchShip& a) const
    {
        Verb("switch");
        j["ship"] = ShipIdOf(a.ship);  // by id, never by catalog index (#356)
    }
    void operator()(const Act::BuyShip& a) const
    {
        Verb("buyShip");
        j["ship"] = ShipIdOf(a.ship);  // by id, never by catalog index (#356)
    }
    void operator()(const Act::InsureShip& a) const
    {
        Verb("insure");
        j["ship"] = ShipIdOf(a.ship);  // by id, never by catalog index (#356)
    }
    void operator()(const Act::PayBounty& a) const
    {
        Verb("payB");
        j["faction"] = a.faction;
    }
    void operator()(const Act::AcceptOffer& a) const
    {
        Verb("accept");
        j["n"] = a.offer;
    }
    void operator()(const Act::CompleteMission& a) const
    {
        Verb("complete");
        j["n"] = a.mission;
    }
    void operator()(const Act::GiveOrder& a) const
    {
        const Orders::Order& o = a.order;
        Verb("order");
        j["kind"] = (int)o.kind;
        if (o.targetId != 0)
            j["target"] = o.targetId;
        if (o.point.x != 0.0f || o.point.y != 0.0f)
            j["point"] = V2(o.point);
        if (o.stopDist != 120.0f)
            j["stop"] = o.stopDist;
        if (o.useWarp)
            j["warp"] = true;
        if (o.untilFull)
            j["full"] = true;
        Text("dest", o.destSystem);
        if (!o.waypoints.empty())
            j["via"] = o.waypoints;
        if (o.preference != 0)
            j["pref"] = o.preference;
        if (!o.blueprint.empty())
        {
            j["bp"] = o.blueprint;
            Text("name", o.name);
        }
    }
    void operator()(const Act::AbortOrder&) const { Verb("abort"); }
    void operator()(const Act::Jump& a) const
    {
        Verb("jump");
        j["id"] = a.gateId;
    }
    void operator()(const Act::Loot& a) const
    {
        Verb("loot");
        j["id"] = a.id;
    }
    void operator()(const Act::Scan&) const { Verb("scan"); }
    void operator()(const Act::Deploy& a) const
    {
        Verb("deploy");
        j["bp"] = a.blueprint;
        j["at"] = V2(a.at);
        Text("name", a.name);
    }
    void operator()(const Act::Dismantle& a) const
    {
        Verb("dismantle");
        j["id"] = a.id;
    }
    void operator()(const Act::SetDefence& a) const
    {
        Verb("defence");
        j["id"] = a.id;
        j["def"] = DefenceJson(a.defence);
    }
    void operator()(const Act::Board& a) const
    {
        Verb("board");
        j["do"] = a.action;
        if (a.id != 0)
            j["id"] = a.id;
        if (!a.giving.Empty())
            j["give"] = BundleJson(a.giving);
        if (!a.asking.Empty())
            j["ask"] = BundleJson(a.asking);
        Text("to", a.to);
        if (a.days != 0)
            j["days"] = a.days;
        if (a.corp)
            j["corp"] = true;
        if (!a.kind.empty())
            j["kind"] = a.kind;
        Text("dest", a.dest);
        if (a.collateral != 0)
            j["col"] = a.collateral;
    }
    void operator()(const Act::Deal& a) const
    {
        Verb("deal");
        j["do"] = a.action;
        Text("with", a.with);
        if (!a.bundle.Empty())
            j["bundle"] = BundleJson(a.bundle);
        if (a.rev != 0)
            j["rev"] = a.rev;
    }
    void operator()(const Act::Lock& a) const
    {
        Verb("lock");
        j["id"] = a.id;
    }
    void operator()(const Act::SetSafety& a) const
    {
        Verb("safety");
        j["level"] = a.level;
    }
    void operator()(const Act::Unlock& a) const
    {
        Verb("unlock");
        j["id"] = a.id;
    }
    void operator()(const Act::SetActive& a) const
    {
        Verb("active");
        j["id"] = a.id;
    }
    void operator()(const Act::Fire& a) const
    {
        Verb("fire");
        j["on"] = a.on;
    }
    void operator()(const Act::Module& a) const
    {
        Verb("module");
        j["slot"] = a.slot;
        j["group"] = a.group;
        j["on"] = a.on;
        if (a.regroup)
            j["regroup"] = true;
    }
};
}  // namespace

std::string EncodeAction(const Action& a)
{
    json j;
    Stamp(j, "act");
    std::visit(ActionWriter{ j }, a);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace Proto

// A command is the one message every client sends sixty times a second, and every byte of
// it is the peer's choice (#341). Nothing is taken on trust: a field of the wrong type makes
// the whole command invalid, a float that is not finite does too (1e39 is a fine double and
// an infinity as a float, and an infinite turn rate became NaN positions broadcast to every
// player in the system), and everything else is clamped to what a client could mean.
namespace
{
// Further than any order could sensibly name: a system is SYSTEM_RADIUS across each way.
constexpr double POINT_LIMIT = 4.0 * (double)World::SYSTEM_RADIUS;
// The longest text a command carries -- a name, a blueprint id. More is not a name.
constexpr size_t TEXT_LIMIT = 256;
// Ids and sequence numbers: any int that is not negative.
constexpr long long ID_MAX = 2147483647LL;

bool ReadFloat(const json& j, const char* key, float def, double lo, double hi, float& out)
{
    out = def;
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_number())
        return false;
    const double v = it->get<double>();
    if (!std::isfinite(v))
        return false;
    out = (float)std::min(hi, std::max(lo, v));
    return true;
}

bool ReadPoint(const json& j, const char* key, Vector2& out)
{
    out = { 0.0f, 0.0f };
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_array() || it->size() != 2)
        return false;
    const json xy = { { "x", (*it)[0] }, { "y", (*it)[1] } };
    return ReadFloat(xy, "x", 0.0f, -POINT_LIMIT, POINT_LIMIT, out.x) &&
           ReadFloat(xy, "y", 0.0f, -POINT_LIMIT, POINT_LIMIT, out.y);
}

// An integer, or false if the field is something else. Outside [lo, hi] it reads as `def`:
// an index past the end of a list is no index, and an id cannot be negative.
bool ReadInt(const json& j, const char* key, int def, long long lo, long long hi, int& out)
{
    out = def;
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_number_integer())
        return false;
    if (it->is_number_unsigned())
    {
        const unsigned long long u = it->get<unsigned long long>();
        if (u <= (unsigned long long)hi && (long long)u >= lo)
            out = (int)u;
        return true;
    }
    const long long v = it->get<long long>();
    if (v >= lo && v <= hi)
        out = (int)v;
    return true;
}

bool ReadBool(const json& j, const char* key, bool& out)
{
    out = false;
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_boolean())
        return false;
    out = it->get<bool>();
    return true;
}

bool ReadText(const json& j, const char* key, std::string& out)
{
    out.clear();
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_string())
        return false;
    out = it->get<std::string>();
    return out.size() <= TEXT_LIMIT;
}

// A list of short texts, at most `most` of them: a route's waypoints (#432).
bool ReadTextList(const json& j, const char* key, size_t most, std::vector<std::string>& out)
{
    out.clear();
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_array() || it->size() > most)
        return false;
    for (const json& t : *it)
    {
        if (!t.is_string() || t.get_ref<const std::string&>().size() > TEXT_LIMIT)
            return false;
        out.push_back(t.get<std::string>());
    }
    return true;
}

// A refit's fit (#279): a list of lines, each four typed fields and nothing else. Bounded,
// because a hull has a few dozen sockets and anything longer is not a fit.
bool ReadFit(const json& j, const char* key, bool& present, std::vector<Ships::FitLine>& out)
{
    constexpr size_t FIT_LINES_MAX = 64;
    present = false;
    out.clear();
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_array() || it->size() > FIT_LINES_MAX)
        return false;
    present = true;
    for (const json& l : *it)
    {
        if (!l.is_object() || l.size() != 4)
            return false;
        Ships::FitLine line;
        if (!ReadText(l, "module", line.module) || !ReadText(l, "in", line.in) ||
            !ReadText(l, "on", line.on) || !ReadInt(l, "count", 0, 0, 64, line.count))
            return false;
        out.push_back(std::move(line));
    }
    return true;
}

// A bundle (#473): at most MAX_LINES goods lines, each a good that exists, an amount and a
// container's id; credits within what a double holds exactly; charts as short texts.
bool ReadBundle(const json& j, const char* key, Exchange::Bundle& out)
{
    out = Exchange::Bundle{};
    const auto it = j.find(key);
    if (it == j.end())
        return true;
    if (!it->is_object())
        return false;
    const auto gs = it->find("goods");
    if (gs != it->end())
    {
        if (!gs->is_array() || gs->size() > Exchange::MAX_LINES)
            return false;
        const int resources = (int)AllResourceTypes().size();
        for (const json& g : *gs)
        {
            if (!g.is_array() || g.size() < 2 || g.size() > 3 || !g[0].is_number_integer() ||
                !g[1].is_number_integer())
                return false;
            Exchange::GoodLine line;
            const long long    type = g[0].get<long long>(), amount = g[1].get<long long>();
            if (type < 0 || type >= resources || amount < 0 || amount > ID_MAX)
                return false;
            line.type = (int)type;
            line.amount = (int)std::min<long long>(amount, Exchange::MAX_UNITS);
            if (g.size() == 3)
            {
                if (!g[2].is_string() || g[2].get_ref<const std::string&>().size() > TEXT_LIMIT)
                    return false;
                line.from = g[2].get<std::string>();
            }
            out.goods.push_back(std::move(line));
        }
    }
    const auto cr = it->find("cr");
    if (cr != it->end())
    {
        if (!cr->is_number_integer())
            return false;
        const long long c = cr->get<long long>();
        if (c < 0 || c > Exchange::MAX_CREDITS)
            return false;
        out.credits = c;
    }
    if (!ReadTextList(*it, "charts", Exchange::MAX_LINES, out.charts) ||
        !ReadTextList(*it, "ships", Exchange::MAX_LINES, out.ships))
        return false;
    const auto st = it->find("structs");
    if (st != it->end())
    {
        if (!st->is_array() || st->size() > Exchange::MAX_LINES)
            return false;
        for (const json& n : *st)
        {
            if (!n.is_number_integer() || n.get<long long>() < 0 || n.get<long long>() > ID_MAX)
                return false;
            out.structures.push_back((int)n.get<long long>());
        }
    }
    return true;
}

bool ReadCommand(const json& j, Proto::Command& out)
{
    const double far = POINT_LIMIT;
    bool         ok = true;
    ok = ok && ReadInt(j, "seq", 0, 0, ID_MAX, out.seq);
    ok = ok && ReadBool(j, "thrust", out.thrust);
    // A turn is an axis, -1 to 1. Fifty turned the ship round in one tick.
    ok = ok && ReadFloat(j, "turn", 0.0f, -1.0, 1.0, out.turn);
    ok = ok && ReadBool(j, "brake", out.brake);
    ok = ok && ReadBool(j, "tStab", out.toggleStabilizer);
    ok = ok && ReadBool(j, "tMine", out.toggleMining);
    ok = ok && ReadInt(j, "target", 0, 0, ID_MAX, out.targetId);
    ok = ok && ReadInt(j, "navMode", 0, 0, 5, out.navMode);
    ok = ok && ReadPoint(j, "nav", out.navTarget);
    ok = ok && ReadFloat(j, "navStop", 0.0f, 0.0, far, out.navStopDist);
    out.navViaSet = j.contains("navVia");
    ok = ok && ReadPoint(j, "navVia", out.navVia);
    ok = ok && ReadInt(j, "navHold", 0, 0, ID_MAX, out.navHoldId);
    ok = ok && ReadFloat(j, "navRange", 0.0f, 0.0, far, out.navRange);
    return ok;
}

// An action's fields, read as strictly as a command's: a field of the wrong type makes the
// whole action invalid (#341). The indices are into fixed lists, so one past the end reads as
// "none" rather than as memory that is not a good.
bool ReadAction(const json& j, Proto::Action& out)
{
    const double far = POINT_LIMIT;
    const int    resources = (int)AllResourceTypes().size();
    const auto   v = j.find("verb");
    if (v == j.end() || !v->is_string())
        return false;
    const std::string verb = v->get<std::string>();
    bool              ok = true;
    bool              present = false;
    auto              type = [&](int& t) { return ReadInt(j, "type", -1, 0, resources - 1, t); };
    auto              text = [&](const char* key, std::string& s) { return ReadText(j, key, s); };
    auto              amount = [&](int& n) { return ReadInt(j, "amt", 0, 0, ID_MAX, n); };
    auto index = [&](const char* key, int& n) { return ReadInt(j, key, -1, 0, ID_MAX, n); };
    // A ship is named by its id (#356); one this catalog has no hull for refuses the verb.
    auto shipKey = [&](const char* key, int& n)
    {
        const auto it = j.find(key);
        return it != j.end() && it->is_string() && ShipKeyFromId(it->get<std::string>(), n);
    };

    if (verb == "dock")
        out = Proto::Act::Dock{};
    else if (verb == "undock")
        out = Proto::Act::Undock{};
    else if (verb == "money")
        out = Proto::Act::DebugMoney{};
    else if (verb == "nameSys")
    {
        Proto::Act::NameSystem a;
        ok = text("name", a.name) && text("sys", a.systemId);
        out = std::move(a);
    }
    else if (verb == "licence")
        out = Proto::Act::BuyLicence{};
    else if (verb == "sellChart")
    {
        Proto::Act::SellChart a;
        ok = text("what", a.what);
        out = std::move(a);
    }
    else if (verb == "refit")
    {
        Proto::Act::Refit a;
        ok = ReadFit(j, "fit", present, a.lines);
        out = std::move(a);
    }
    else if (verb == "saveD")
    {
        Proto::Act::SaveDesign a;
        ok = text("name", a.name) && ReadFit(j, "fit", present, a.lines);
        out = std::move(a);
    }
    else if (verb == "applyD")
    {
        Proto::Act::ApplyDesign a;
        ok = text("name", a.name);
        out = std::move(a);
    }
    else if (verb == "renameD")
    {
        Proto::Act::RenameDesign a;
        ok = text("name", a.name) && text("to", a.to);
        out = std::move(a);
    }
    else if (verb == "deleteD")
    {
        Proto::Act::DeleteDesign a;
        ok = text("name", a.name);
        out = std::move(a);
    }
    else if (verb == "livery")
    {
        Proto::Act::SetLivery a;
        ok = text("livery", a.livery);
        out = std::move(a);
    }
    else if (verb == "move")
    {
        Proto::Act::Move a;
        ok = text("from", a.from) && text("to", a.to) && type(a.type) && amount(a.amount);
        out = std::move(a);
    }
    else if (verb == "sell")
    {
        Proto::Act::Sell a;
        ok = type(a.type) && amount(a.amount) && text("from", a.from);
        out = std::move(a);
    }
    else if (verb == "buy")
    {
        Proto::Act::Buy a;
        ok = type(a.type) && amount(a.amount) && text("to", a.to);
        out = std::move(a);
    }
    else if (verb == "rent")
    {
        Proto::Act::RentHangar a;
        ok = amount(a.amount);
        out = std::move(a);
    }
    else if (verb == "assets")
        out = Proto::Act::RequestAssets{};
    else if (verb == "deliver")
    {
        Proto::Act::Deliver a;
        ok = text("from", a.from) && type(a.type) && amount(a.amount);
        out = std::move(a);
    }
    else if (verb == "switch")
    {
        Proto::Act::SwitchShip a;
        ok = shipKey("ship", a.ship);
        out = std::move(a);
    }
    else if (verb == "buyShip")
    {
        Proto::Act::BuyShip a;
        ok = shipKey("ship", a.ship);
        out = std::move(a);
    }
    else if (verb == "insure")
    {
        Proto::Act::InsureShip a;
        ok = shipKey("ship", a.ship);
        out = std::move(a);
    }
    else if (verb == "payB")
    {
        Proto::Act::PayBounty a;
        ok = text("faction", a.faction);
        out = std::move(a);
    }
    else if (verb == "accept")
    {
        Proto::Act::AcceptOffer a;
        ok = index("n", a.offer);
        out = std::move(a);
    }
    else if (verb == "complete")
    {
        Proto::Act::CompleteMission a;
        ok = index("n", a.mission);
        out = std::move(a);
    }
    else if (verb == "order")
    {
        Proto::Act::GiveOrder a;
        Orders::Order&        o = a.order;
        int                   kind = 0;
        ok = ReadInt(j, "kind", 0, 0, (int)Orders::Kind::Build, kind) &&
             ReadInt(j, "target", 0, 0, ID_MAX, o.targetId) && ReadPoint(j, "point", o.point) &&
             ReadFloat(j, "stop", 120.0f, 0.0, far, o.stopDist) && ReadBool(j, "warp", o.useWarp) &&
             ReadBool(j, "full", o.untilFull) && text("dest", o.destSystem) &&
             ReadTextList(j, "via", Proto::ROUTE_WAYPOINTS_MAX, o.waypoints) &&
             ReadInt(j, "pref", 0, 0, Route::PREFERENCE_MAX, o.preference) &&
             text("bp", o.blueprint) && text("name", o.name);
        o.kind = (Orders::Kind)kind;
        out = std::move(a);
    }
    else if (verb == "abort")
        out = Proto::Act::AbortOrder{};
    else if (verb == "jump")
    {
        Proto::Act::Jump a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.gateId);
        out = std::move(a);
    }
    else if (verb == "loot")
    {
        Proto::Act::Loot a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        out = std::move(a);
    }
    else if (verb == "scan")
        out = Proto::Act::Scan{};
    else if (verb == "deploy")
    {
        Proto::Act::Deploy a;
        ok = text("bp", a.blueprint) && ReadPoint(j, "at", a.at) && text("name", a.name);
        out = std::move(a);
    }
    else if (verb == "dismantle")
    {
        Proto::Act::Dismantle a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        out = std::move(a);
    }
    else if (verb == "defence")
    {
        Proto::Act::SetDefence a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        if (ok && j.contains("def"))
            ok = DefenceFrom(j["def"], a.defence);
        out = std::move(a);
    }
    else if (verb == "board")
    {
        Proto::Act::Board a;
        ok = text("do", a.action) && ReadInt(j, "id", 0, 0, ID_MAX, a.id) &&
             ReadBundle(j, "give", a.giving) && ReadBundle(j, "ask", a.asking) &&
             text("to", a.to) && ReadInt(j, "days", 0, 0, 365, a.days) &&
             ReadBool(j, "corp", a.corp) && text("kind", a.kind) && text("dest", a.dest);
        if (ok)
        {
            const auto col = j.find("col");
            if (col != j.end())
            {
                const long long c = col->is_number_integer() ? col->get<long long>() : -1;
                if (c < 0 || c > Exchange::MAX_CREDITS)
                    ok = false;
                else
                    a.collateral = c;
            }
        }
        out = std::move(a);
    }
    else if (verb == "deal")
    {
        Proto::Act::Deal a;
        ok = text("do", a.action) && text("with", a.with) && ReadBundle(j, "bundle", a.bundle) &&
             ReadInt(j, "rev", 0, 0, ID_MAX, a.rev);
        out = std::move(a);
    }
    else if (verb == "lock")
    {
        Proto::Act::Lock a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        out = std::move(a);
    }
    else if (verb == "safety")
    {
        Proto::Act::SetSafety a;
        ok = ReadInt(j, "level", 0, 0, 2, a.level);
        out = std::move(a);
    }
    else if (verb == "unlock")
    {
        Proto::Act::Unlock a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        out = std::move(a);
    }
    else if (verb == "active")
    {
        Proto::Act::SetActive a;
        ok = ReadInt(j, "id", 0, 0, ID_MAX, a.id);
        out = std::move(a);
    }
    else if (verb == "fire")
    {
        Proto::Act::Fire a;
        ok = ReadBool(j, "on", a.on);
        out = std::move(a);
    }
    else if (verb == "module")
    {
        Proto::Act::Module a;
        ok = ReadInt(j, "slot", 0, 0, 64, a.slot) && ReadInt(j, "group", 0, 0, 64, a.group) &&
             ReadInt(j, "on", -1, -1, 1, a.on) && ReadBool(j, "regroup", a.regroup);
        out = std::move(a);
    }
    else
        return false;  // a verb this build does not know
    return ok;
}
}  // namespace

namespace Proto
{

bool DecodeCommand(const std::string& s, Command& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "cmd")
        return false;
    Command c;
    if (!ReadCommand(j, c))
        return false;
    out = std::move(c);
    return true;
}

bool DecodeAction(const std::string& s, Action& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "act")
        return false;
    Action a;
    if (!ReadAction(j, a))
        return false;
    out = std::move(a);
    return true;
}

}  // namespace Proto

// --- Snapshots on the wire (#349) ---------------------------------------------------------

namespace Proto
{
// One entity as the wire holds it: its fields as integers and strings, without its id, and a
// field at its default absent. Two of these are equal exactly when the client would rebuild
// the same entity from them, which is what makes "unchanged" a comparison rather than a guess.
struct EntityWire
{
    json j;
};

// Everything in a snapshot that persists from one to the next: the player, the market, the
// missions and the entities. Fires, journal entries and trade acknowledgements happen once
// and are carried by the message they happen in, never by a state.
struct SnapshotState
{
    std::string                                      sys;
    json                                             player = json::object();
    json                                             market = json::array();
    json                                             belts = json::array();
    json                                             offers = json::array();
    json                                             active = json::array();
    std::map<int, std::shared_ptr<const EntityWire>> ents;
};
}  // namespace Proto

namespace
{
using Proto::EntityWire;
using Proto::SnapshotState;

// The wire's units. A hundredth of a world unit is far below a pixel at any zoom (#16); at a
// million units out it is a nine-digit integer, comfortably inside an int.
constexpr double POS_UNIT = 100.0;
constexpr double ANGLE_UNIT = 1000.0;  // milliradians
constexpr double HULL_UNIT = 1000.0;   // thousandths of the hull
constexpr double SIZE_UNIT = 100.0;
constexpr double STATUS_UNIT = 100.0;  // hundredths of a security status point
constexpr double VEL_UNIT = 10.0;      // tenths of a unit a second
// A far entity's heading, in milliradians: about three degrees, which is what a dot on the
// sensor screen can show.
constexpr long long FAR_ANGLE_STEP = 50;

long long Quantise(double v, double unit)
{
    if (!std::isfinite(v))
        return 0;
    return std::llround(v * unit);
}

// `grid` 0 is the near quality; otherwise the position is snapped to multiples of it.
EntityWire WireOf(const Proto::EntitySnapshot& e, float grid)
{
    EntityWire w;
    json&      j = w.j;
    j = json::object();
    j["k"] = (int)e.kind;
    Vector2 p = e.pos;
    if (grid > 0.0f)
        p = { std::round(p.x / grid) * grid, std::round(p.y / grid) * grid };
    j["p"] = json::array({ Quantise(p.x, POS_UNIT), Quantise(p.y, POS_UNIT) });
    long long h = Quantise(e.heading, ANGLE_UNIT);
    if (grid > 0.0f)
        h = (h / FAR_ANGLE_STEP) * FAR_ANGLE_STEP;
    if (h != 0)
        j["h"] = h;
    if (e.size != 0.0f)
        j["s"] = Quantise(e.size, SIZE_UNIT);
    if (e.faction != Factions::Unaffiliated())
        j["f"] = FacJ(e.faction);
    if (e.role != -1)
        j["r"] = e.role;
    const long long hp = Quantise(e.hullFrac, HULL_UNIT);
    if (hp != (long long)HULL_UNIT)
        j["hp"] = hp;
    const long long ar = Quantise(e.armourFrac, HULL_UNIT);
    if (ar != (long long)HULL_UNIT)
        j["ar"] = ar;
    const long long sh = Quantise(e.shieldFrac, HULL_UNIT);
    if (sh != (long long)HULL_UNIT)
        j["sh"] = sh;
    if (grid <= 0.0f && (e.vel.x != 0.0f || e.vel.y != 0.0f))
        j["v"] = json::array({ Quantise(e.vel.x, VEL_UNIT), Quantise(e.vel.y, VEL_UNIT) });
    if (e.ore != -1)
        j["o"] = e.ore;
    if (e.cargo >= 0 && e.cargoAmount > 0)
        j["cg"] = json::array({ e.cargo, e.cargoAmount });
    if (!e.name.empty())
        j["n"] = e.name;
    if (!e.design.empty())
        j["d"] = e.design;
    if (!e.livery.empty())
        j["lv"] = e.livery;
    if (e.criminal)
        j["cr"] = 1;
    const long long status = Quantise(e.securityStatus, STATUS_UNIT);
    if (status != 0)
        j["ss"] = status;
    return w;
}

// An integer field of a wire object, or `def` when it is absent or not an integer.
long long IntOf(const json& j, const char* key, long long def)
{
    const auto it = j.find(key);
    return it != j.end() && it->is_number_integer() ? it->get<long long>() : def;
}

Proto::EntitySnapshot EntityOf(int id, const json& j)
{
    Proto::EntitySnapshot e;
    e.id = id;
    e.kind = (EntityKind)IntOf(j, "k", 0);
    const auto p = j.find("p");
    if (p != j.end() && p->is_array() && p->size() == 2 && (*p)[0].is_number_integer() &&
        (*p)[1].is_number_integer())
        e.pos = { (float)((double)(*p)[0].get<long long>() / POS_UNIT),
                  (float)((double)(*p)[1].get<long long>() / POS_UNIT) };
    e.heading = (float)((double)IntOf(j, "h", 0) / ANGLE_UNIT);
    e.size = (float)((double)IntOf(j, "s", 0) / SIZE_UNIT);
    e.faction = ToFac(Val(j, "f", json()));
    e.role = (int)IntOf(j, "r", -1);
    e.hullFrac = (float)((double)IntOf(j, "hp", (long long)HULL_UNIT) / HULL_UNIT);
    e.armourFrac = (float)((double)IntOf(j, "ar", (long long)HULL_UNIT) / HULL_UNIT);
    e.shieldFrac = (float)((double)IntOf(j, "sh", (long long)HULL_UNIT) / HULL_UNIT);
    if (const auto v = j.find("v"); v != j.end() && v->is_array() && v->size() == 2 &&
                                    (*v)[0].is_number_integer() && (*v)[1].is_number_integer())
        e.vel = { (float)((double)(*v)[0].get<long long>() / VEL_UNIT),
                  (float)((double)(*v)[1].get<long long>() / VEL_UNIT) };
    e.ore = (int)IntOf(j, "o", -1);
    const auto cg = j.find("cg");
    if (cg != j.end() && cg->is_array() && cg->size() == 2 && (*cg)[0].is_number_integer() &&
        (*cg)[1].is_number_integer())
    {
        e.cargo = (*cg)[0].get<int>();
        e.cargoAmount = (*cg)[1].get<int>();
    }
    e.name = TextOf(j, "n");
    e.design = TextOf(j, "d");
    e.livery = TextOf(j, "lv");
    e.criminal = IntOf(j, "cr", 0) != 0;
    e.securityStatus = (float)((double)IntOf(j, "ss", 0) / STATUS_UNIT);
    return e;
}

json PlayerJson(const Proto::PlayerView& p)
{
    json j = { { "pos", V2(p.pos) },
               { "vel", V2(p.vel) },
               { "hdg", p.heading },
               { "hull", p.hull },
               { "maxHull", p.maxHull },
               { "sh", p.shields },
               { "maxSh", p.maxShields },
               { "ar", p.armour },
               { "maxAr", p.maxArmour },
               { "shw", Round2(p.shieldWait) },
               { "en", Round2(p.energy) },
               { "maxEn", Round2(p.maxEnergy) },
               { "rch", Round2(p.recharge) },
               { "cargo", p.cargoUsed },
               { "cargoCap", p.cargoCap },
               { "oreCap", p.oreCap },
               { "warp", p.warpPhase },
               { "warpAlign", p.warpAlign },
               { "warpTgt", V2(p.warpTarget) },
               { "warpDrop", p.warpDrop },
               { "ap", p.autopilot },
               { "apTgt", V2(p.apTarget) },
               { "apStop", p.apStop },
               { "hold", p.holdMode },
               { "holdId", p.holdTargetId },
               { "holdR", Round2(p.holdRange) },
               { "stab", p.stabilizer },
               { "mine", p.mining },
               { "weap", p.weaponOn },
               { "docked", p.docked },
               { "dockId", p.dockedStationId },
               { "nearStation", p.nearbyStationId },
               { "lastInput", p.lastInput },
               { "cargoT", p.cargoByType },
               { "money", p.money },
               { "rep", PerFactionJson(p.reputation) },
               { "bounty", PerFactionJson(p.bounty) },
               { "skillXp", p.skillXp },
               { "ordKind", p.orderKind },
               { "ordStatus", p.orderStatus },
               { "ordId", p.orderId },
               { "ordDetail", p.orderDetail },
               { "ships", ShipIds(p.ownedShips) },
               { "shipAt", p.shipPlaces },
               { "shipHere", p.shipHere },
               { "shipDesigns", p.shipDesigns },
               { "ship", ShipIdOf(p.shipIndex) } };
    if (!p.livery.empty())
        j["livery"] = p.livery;
    if (p.warpViaSet)  // only during the first leg of a bent warp
        j["warpVia"] = V2(p.warpVia);
    // Under the law (#431 slice 10): only once there is something to say.
    if (p.securityStatus != 0.0f)
        j["secSt"] = Round2(p.securityStatus);
    if (p.criminalLeft > 0.0)
        j["crimLeft"] = std::ceil(p.criminalLeft);  // whole seconds
    if (p.safety != 0)
        j["safety"] = p.safety;  // green is the default and is not sent (#651)
    // Only when there is one; as a field of the player it goes again only when it changes.
    if (!p.library.empty())
    {
        json lib = json::array();
        for (const Proto::SavedDesign& d : p.library)
            lib.push_back(json::array({ d.name, d.design }));
        j["lib"] = lib;
    }
    // Only once a ship has been insured or lost (#344); then only when it changes.
    for (double cover : p.insured)
        if (cover > 0.0)
        {
            j["insured"] = p.insured;
            break;
        }
    if (p.loss.seq > 0)
        j["loss"] = { { "seq", p.loss.seq },     { "hull", p.loss.hull }, { "sys", p.loss.system },
                      { "value", p.loss.value }, { "paid", p.loss.paid }, { "cargo", p.loss.cargo },
                      { "woke", p.loss.wokeAt } };
    // Targeting (#619): only a ship that can lock says so, and what is locked or locking it.
    if (p.lockMax > 0)
    {
        j["lockMax"] = p.lockMax;
        j["lockR"] = Round2(p.lockRange);
        if (!p.locks.empty())
        {
            json ls = json::array();
            for (const Proto::LockView& l : p.locks)
                ls.push_back(
                    json::array({ l.id, Round2(l.progress), l.held ? 1 : 0, l.active ? 1 : 0 }));
            j["locks"] = std::move(ls);
        }
        if (!p.lockedBy.empty())
        {
            json ls = json::array();
            for (const Proto::LockedByView& l : p.lockedBy)
                ls.push_back(json::array({ l.id, l.held ? 1 : 0 }));
            j["lockedBy"] = std::move(ls);
        }
    }
    // The module bar (#619 slice 3): [part, kind, on, group, cycle, left, why] per slot.
    if (!p.modules.empty())
    {
        json ms = json::array();
        for (const Proto::ModuleView& m : p.modules)
            ms.push_back(json::array({ m.id, m.kind, m.on ? 1 : 0, m.group, Round2(m.cycle),
                                       Round2(m.left), m.why, Round2(m.energy), m.ammo }));
        j["mods"] = std::move(ms);
    }
    // Only where there is something to scan or a pass under way (#346).
    if (p.scan.until > 0.0 || !p.scan.sigs.empty())
    {
        json sigs = json::array();
        for (const Proto::SignatureView& g : p.scan.sigs)
        {
            json gj = { { "code", g.code }, { "p", Round2(g.progress) } };
            if (!g.kind.empty())
                gj["kind"] = g.kind;
            if (g.id != 0)
                gj["id"] = g.id;
            if (!g.dest.empty())
                gj["dest"] = g.dest;
            if (!g.matter.empty())
                gj["mat"] = g.matter;
            if (!g.phase.empty())
                gj["ph"] = g.phase;
            if (!g.richness.empty())
                gj["rich"] = g.richness;
            sigs.push_back(std::move(gj));
        }
        j["scan"] = { { "until", p.scan.until },
                      { "secs", p.scan.seconds },
                      { "pow", Round2(p.scan.power) },
                      { "sigs", sigs } };
    }
    // Only where building takes a licence (#431 slice 6).
    if (!p.licence.holder.empty())
        j["lic"] = LicenceJson(p.licence);
    // Only docked at a storage of the pilot's side (#438).
    if (p.storageCap > 0)
    {
        j["store"] = { { "cap", p.storageCap },
                       { "used", p.storageUsed },
                       { "t", p.storedByType } };
        if (!p.divisions.empty())  // (#472 slice 5)
        {
            json divs = json::array();
            for (const Proto::DivisionView& d : p.divisions)
                divs.push_back({ { "id", d.id },
                                 { "name", d.name },
                                 { "t", d.goods },
                                 { "cap", d.capacity },
                                 { "put", d.canPut },
                                 { "take", d.canTake } });
            j["store"]["div"] = divs;
        }
    }
    if (p.hasAssets)  // (#472 slice 9)
    {
        json as = json::array();
        for (const Proto::AssetView& a : p.assets)
            as.push_back({ { "kind", a.kind },
                           { "name", a.name },
                           { "sys", a.system },
                           { "sysName", a.systemName },
                           { "t", a.goods },
                           { "note", a.note },
                           { "locked", a.locked } });
        j["assets"] = as;
    }
    if (p.hasOffers)  // (#473 slice 5)
    {
        j["offers"] = Proto::OffersJson(p.offers);
        j["dests"] = p.destinations;  // (#648)
        j["postfee"] = p.postingFee;
    }
    if (!p.locked.empty())  // (#472 slice 6)
    {
        json lk = json::array();
        for (const Proto::LockedHangarView& l : p.locked)
            lk.push_back({ { "key", l.key },
                           { "name", l.name },
                           { "sys", l.system },
                           { "t", l.goods },
                           { "fee", l.fee },
                           { "h", l.hours },
                           { "why", l.why },
                           { "hostile", l.hostile } });
        j["lock"] = lk;
    }
    if (!p.shipments.empty())
    {
        json sh = json::array();
        for (const Proto::ShipmentView& s : p.shipments)
            sh.push_back(
                { { "from", s.from }, { "to", s.to }, { "h", s.hours }, { "t", s.goods } });
        j["freight"] = sh;  // not "ship": that is the flown hull (#554)
    }
    if (!p.board.empty())  // exchange contracts (#473)
    {
        json board = json::array();
        for (const Proto::DealView& d : p.board)
            board.push_back(Proto::DealJson(d));
        j["board"] = std::move(board);
    }
    if (!p.trade.Empty())  // a direct trade, or who asks for one (#473)
        j["trade"] = Proto::TradeJson(p.trade);
    if (p.hangar.capacity > 0)  // (#472)
        j["hgr"] = { { "cap", p.hangar.capacity },     { "free", p.hangar.free },
                     { "rent", p.hangar.rented },      { "most", p.hangar.most },
                     { "rate", p.hangar.rentPerUnit }, { "days", p.hangar.periodDays },
                     { "until", p.hangar.paidUntil },  { "owed", p.hangar.owed },
                     { "t", p.hangar.goods } };
    return j;
}

void ReadPlayer(const json& pj, Proto::PlayerView& p)
{
    p.pos = ToV2(Val(pj, "pos", json::array()));
    p.vel = ToV2(Val(pj, "vel", json::array()));
    p.heading = Val(pj, "hdg", 0.0f);
    p.hull = Val(pj, "hull", 0.0f);
    p.maxHull = Val(pj, "maxHull", 0.0f);
    p.shields = Val(pj, "sh", 0.0f);
    p.maxShields = Val(pj, "maxSh", 0.0f);
    p.armour = Val(pj, "ar", 0.0f);
    p.maxArmour = Val(pj, "maxAr", 0.0f);
    p.shieldWait = Val(pj, "shw", 0.0f);
    p.energy = Val(pj, "en", 0.0f);
    p.maxEnergy = Val(pj, "maxEn", 0.0f);
    p.recharge = Val(pj, "rch", 0.0f);
    p.cargoUsed = Val(pj, "cargo", 0);
    p.cargoCap = Val(pj, "cargoCap", 0);
    p.oreCap = Val(pj, "oreCap", 0);
    p.warpPhase = Val(pj, "warp", 0);
    p.warpAlign = Val(pj, "warpAlign", 0.0f);
    p.warpTarget = pj.contains("warpTgt") ? ToV2(pj["warpTgt"]) : Vector2{ 0.0f, 0.0f };
    p.warpDrop = Val(pj, "warpDrop", 0.0f);
    p.warpViaSet = pj.contains("warpVia");
    p.warpVia = p.warpViaSet ? ToV2(pj["warpVia"]) : Vector2{ 0.0f, 0.0f };
    p.autopilot = Val(pj, "ap", false);
    p.apTarget = pj.contains("apTgt") ? ToV2(pj["apTgt"]) : Vector2{ 0.0f, 0.0f };
    p.apStop = Val(pj, "apStop", 0.0f);
    p.holdMode = Val(pj, "hold", 0);
    p.holdTargetId = Val(pj, "holdId", 0);
    p.holdRange = Val(pj, "holdR", 0.0f);
    p.stabilizer = Val(pj, "stab", true);
    p.mining = Val(pj, "mine", false);
    p.weaponOn = Val(pj, "weap", false);
    p.docked = Val(pj, "docked", false);
    p.dockedStationId = Val(pj, "dockId", 0);
    p.nearbyStationId = Val(pj, "nearStation", 0);
    p.lastInput = Val(pj, "lastInput", 0);
    p.cargoByType = Val(pj, "cargoT", std::vector<int>{});
    p.money = Val(pj, "money", 0.0);
    p.reputation = ToPerFaction<float>(Val(pj, "rep", json()));
    p.bounty = ToPerFaction<double>(Val(pj, "bounty", json()));
    p.skillXp = Val(pj, "skillXp", std::vector<float>{});
    p.securityStatus = Val(pj, "secSt", 0.0f);
    p.criminalLeft = Val(pj, "crimLeft", 0.0);
    p.safety = Val(pj, "safety", 0);
    p.orderKind = Val(pj, "ordKind", 0);
    p.orderStatus = Val(pj, "ordStatus", 0);
    p.orderId = Val(pj, "ordId", 0);
    p.orderDetail = Val(pj, "ordDetail", std::string());
    p.ownedShips
        .clear();  // an id this catalog has no hull for stays as -1, so the lists beside it line up
    for (const std::string& id : Val(pj, "ships", std::vector<std::string>{}))
    {
        int key = -1;
        ShipKeyFromId(id, key);
        p.ownedShips.push_back(key);
    }
    p.shipPlaces = Val(pj, "shipAt", std::vector<std::string>{});
    p.shipHere = Val(pj, "shipHere", std::vector<int>{});
    p.shipDesigns = Val(pj, "shipDesigns", std::vector<std::string>{});
    p.shipIndex = 0;
    ShipKeyFromId(Val(pj, "ship", std::string()), p.shipIndex);
    p.livery = TextOf(pj, "livery");
    p.insured = Val(pj, "insured", std::vector<double>{});
    p.loss = Proto::LossView{};
    const auto loss = pj.find("loss");
    if (loss != pj.end() && loss->is_object())
    {
        p.loss.seq = loss->value("seq", 0);
        p.loss.hull = loss->value("hull", std::string());
        p.loss.system = loss->value("sys", std::string());
        p.loss.value = loss->value("value", 0.0);
        p.loss.paid = loss->value("paid", 0.0);
        p.loss.cargo = loss->value("cargo", 0);
        p.loss.wokeAt = loss->value("woke", std::string());
    }
    p.lockMax = Val(pj, "lockMax", 0);
    p.lockRange = Val(pj, "lockR", 0.0f);
    p.locks.clear();
    p.lockedBy.clear();
    if (const auto ls = pj.find("locks"); ls != pj.end() && ls->is_array())
        for (const json& l : *ls)
            if (l.is_array() && l.size() == 4 && l[0].is_number_integer())
            {
                Proto::LockView v;
                v.id = l[0].get<int>();
                v.progress = l[1].is_number() ? l[1].get<float>() : 0.0f;
                v.held = l[2].is_number() && l[2].get<int>() != 0;
                v.active = l[3].is_number() && l[3].get<int>() != 0;
                p.locks.push_back(v);
            }
    if (const auto ls = pj.find("lockedBy"); ls != pj.end() && ls->is_array())
        for (const json& l : *ls)
            if (l.is_array() && l.size() == 2 && l[0].is_number_integer())
                p.lockedBy.push_back({ l[0].get<int>(), l[1].is_number() && l[1].get<int>() != 0 });
    p.modules.clear();
    if (const auto ms = pj.find("mods"); ms != pj.end() && ms->is_array())
        for (const json& m : *ms)
            if (m.is_array() && (m.size() == 7 || m.size() == 9) && m[0].is_string() &&
                m[1].is_number_integer() && m[2].is_number() && m[3].is_number_integer() &&
                m[4].is_number() && m[5].is_number() && m[6].is_string())
            {
                Proto::ModuleView v;
                v.id = m[0].get<std::string>();
                v.kind = m[1].get<int>();
                v.on = m[2].get<int>() != 0;
                v.group = m[3].get<int>();
                v.cycle = m[4].get<float>();
                v.left = m[5].get<float>();
                v.why = m[6].get<std::string>();
                if (m.size() == 9 && m[7].is_number() && m[8].is_number_integer())
                {
                    v.energy = m[7].get<float>();
                    v.ammo = m[8].get<int>();
                }
                p.modules.push_back(std::move(v));
            }
    p.scan = Proto::ScanView{};
    const auto scan = pj.find("scan");
    if (scan != pj.end() && scan->is_object())
    {
        p.scan.until = scan->value("until", 0.0);
        p.scan.seconds = scan->value("secs", 0.0);
        p.scan.power = scan->value("pow", 1.0);
        const auto sigs = scan->find("sigs");
        if (sigs != scan->end() && sigs->is_array())
            for (const json& gj : *sigs)
            {
                if (!gj.is_object())
                    continue;
                Proto::SignatureView g;
                g.code = Val(gj, "code", std::string());
                g.progress = Val(gj, "p", 0.0f);
                g.kind = Val(gj, "kind", std::string());
                g.id = Val(gj, "id", 0);
                g.dest = Val(gj, "dest", std::string());
                g.matter = Val(gj, "mat", std::string());
                g.phase = Val(gj, "ph", std::string());
                g.richness = Val(gj, "rich", std::string());
                p.scan.sigs.push_back(std::move(g));
            }
    }
    p.storageCap = 0;
    p.storageUsed = 0;
    p.storedByType.clear();
    p.divisions.clear();
    const auto store = pj.find("store");
    if (store != pj.end() && store->is_object())
    {
        p.storageCap = store->value("cap", 0);
        p.storageUsed = store->value("used", 0);
        p.storedByType = store->value("t", std::vector<int>{});
        const auto divs = store->find("div");
        if (divs != store->end() && divs->is_array())
            for (const json& dj : *divs)
            {
                if (!dj.is_object())
                    continue;
                Proto::DivisionView d;
                d.id = Val(dj, "id", std::string());
                d.name = Val(dj, "name", std::string());
                d.goods = Val(dj, "t", std::vector<int>{});
                d.capacity = Val(dj, "cap", 0);
                d.canPut = Val(dj, "put", true);
                d.canTake = Val(dj, "take", true);
                p.divisions.push_back(std::move(d));
            }
    }
    p.locked.clear();
    p.shipments.clear();
    p.assets.clear();
    p.hasAssets = false;
    p.offers.clear();
    p.hasOffers = pj.contains("offers");
    p.destinations.clear();
    p.postingFee = 0.0;
    if (p.hasOffers)
    {
        p.offers = Proto::ReadOffers(pj, "offers");
        if (pj.contains("dests") && pj["dests"].is_array())
            for (const json& d : pj["dests"])
                if (d.is_string())
                    p.destinations.push_back(d.get<std::string>());
        p.postingFee = pj.value("postfee", 0.0);
    }
    const auto assets = pj.find("assets");
    if (assets != pj.end() && assets->is_array())
    {
        p.hasAssets = true;
        for (const json& aj : *assets)
        {
            if (!aj.is_object())
                continue;
            Proto::AssetView a;
            a.kind = Val(aj, "kind", std::string());
            a.name = Val(aj, "name", std::string());
            a.system = Val(aj, "sys", std::string());
            a.systemName = Val(aj, "sysName", std::string());
            a.goods = Val(aj, "t", std::vector<int>{});
            a.note = Val(aj, "note", std::string());
            a.locked = Val(aj, "locked", false);
            p.assets.push_back(std::move(a));
        }
    }
    const auto lock = pj.find("lock");
    if (lock != pj.end() && lock->is_array())
        for (const json& lj : *lock)
        {
            if (!lj.is_object())
                continue;
            Proto::LockedHangarView l;
            l.key = Val(lj, "key", std::string());
            l.name = Val(lj, "name", std::string());
            l.system = Val(lj, "sys", std::string());
            l.goods = Val(lj, "t", std::vector<int>{});
            l.fee = Val(lj, "fee", 0.0);
            l.hours = Val(lj, "h", 0.0);
            l.why = Val(lj, "why", std::string());
            l.hostile = Val(lj, "hostile", false);
            p.locked.push_back(std::move(l));
        }
    const auto shp = pj.find("freight");
    if (shp != pj.end() && shp->is_array())
        for (const json& sj : *shp)
        {
            if (!sj.is_object())
                continue;
            Proto::ShipmentView s;
            s.from = Val(sj, "from", std::string());
            s.to = Val(sj, "to", std::string());
            s.hours = Val(sj, "h", 0.0);
            s.goods = Val(sj, "t", std::vector<int>{});
            p.shipments.push_back(std::move(s));
        }
    p.hangar = Proto::HangarView{};
    const auto hgr = pj.find("hgr");
    if (hgr != pj.end() && hgr->is_object())
    {
        p.hangar.capacity = hgr->value("cap", 0);
        p.hangar.free = hgr->value("free", 0);
        p.hangar.rented = hgr->value("rent", 0);
        p.hangar.most = hgr->value("most", 0);
        p.hangar.rentPerUnit = hgr->value("rate", 0.0);
        p.hangar.periodDays = hgr->value("days", 0.0);
        p.hangar.paidUntil = hgr->value("until", 0.0);
        p.hangar.owed = hgr->value("owed", 0.0);
        p.hangar.goods = hgr->value("t", std::vector<int>{});
    }
    p.board.clear();
    const auto board = pj.find("board");
    if (board != pj.end() && board->is_array())
        for (const json& d : *board)
            p.board.push_back(Proto::ReadDeal(d));
    p.trade = Proto::TradeView{};
    const auto trade = pj.find("trade");
    if (trade != pj.end())
        Proto::ReadTrade(*trade, p.trade);
    p.licence = Proto::LicenceView{};
    const auto lic = pj.find("lic");
    if (lic != pj.end() && lic->is_object())
        p.licence = LicenceFrom(*lic);
    p.library.clear();
    const auto lib = pj.find("lib");
    if (lib != pj.end() && lib->is_array())
        for (const json& e : *lib)
            if (e.is_array() && e.size() == 2 && e[0].is_string() && e[1].is_string())
                p.library.push_back({ e[0].get<std::string>(), e[1].get<std::string>() });
}

json MissionsJson(const std::vector<Proto::MissionView>& v)
{
    json a = json::array();
    for (const Proto::MissionView& m : v)
        a.push_back(MissionJson(m));
    return a;
}

// The market as one list of [bid, ask, stock] per good (#343): it changes as a whole when
// anybody trades, so a delta sends it whole or not at all.
json MarketJson(const Proto::Snapshot& s)
{
    json m = json::array();
    for (size_t i = 0; i < s.marketPrices.size(); i++)
        m.push_back({ s.marketPrices[i], i < s.marketAsk.size() ? s.marketAsk[i] : 0.0f,
                      i < s.marketStock.size() ? s.marketStock[i] : 0,
                      i < s.marketTarget.size() ? s.marketTarget[i] : 0,
                      i < s.marketMakes.size() ? s.marketMakes[i] : 0 });
    return m;
}

// What is left of the belts (#348), as [id, ore, full, cap] each: sent whole when any of it moves.
json BeltsJson(const Proto::Snapshot& s)
{
    json b = json::array();
    for (const Proto::Snapshot::BeltOre& o : s.belts)
        b.push_back({ o.id, o.ore, o.max, o.cap });
    return b;
}

void ReadBelts(const json& b, Proto::Snapshot& out)
{
    for (const json& line : b)
        if (line.is_array() && line.size() == 4 && line[0].is_number_integer() &&
            line[1].is_number_integer() && line[2].is_number_integer() &&
            line[3].is_number_integer())
            out.belts.push_back(
                { line[0].get<int>(), line[1].get<int>(), line[2].get<int>(), line[3].get<int>() });
}

void ReadMarket(const json& m, Proto::Snapshot& out)
{
    for (const json& line : m)
    {
        if (!line.is_array() || (line.size() < 3 || line.size() > 5) || !line[0].is_number() ||
            !line[1].is_number() || !line[2].is_number())
            continue;
        out.marketPrices.push_back(line[0].get<float>());
        out.marketAsk.push_back(line[1].get<float>());
        out.marketStock.push_back(line[2].get<int>());
        out.marketTarget.push_back(line.size() >= 4 && line[3].is_number() ? line[3].get<int>()
                                                                           : 0);
        out.marketMakes.push_back(line.size() == 5 && line[4].is_number() ? line[4].get<int>() : 0);
    }
}

// The persistent half of `s`, every entity at the near quality: a whole snapshot's state.
std::shared_ptr<SnapshotState> StateOf(const Proto::Snapshot& s)
{
    auto st = std::make_shared<SnapshotState>();
    st->sys = s.systemId;
    st->player = PlayerJson(s.player);
    st->market = MarketJson(s);
    st->belts = BeltsJson(s);
    st->offers = MissionsJson(s.missionOffers);
    st->active = MissionsJson(s.missionActive);
    for (const Proto::EntitySnapshot& e : s.entities)
        st->ents[e.id] = std::make_shared<EntityWire>(WireOf(e, 0.0f));
    return st;
}

// What `cur` says that `base` does not, written into the message `out`. No base: everything.
// An object's fields are sent when they differ and as null when they went back to their
// default; an entity's position, when it had one before, as the integer step from it.
void WriteDelta(const SnapshotState* base, const SnapshotState& cur, json& out)
{
    static const SnapshotState none;
    const SnapshotState&       b = base != nullptr ? *base : none;

    json pl = json::object();
    for (auto it = cur.player.begin(); it != cur.player.end(); ++it)
    {
        const auto was = b.player.find(it.key());
        if (was == b.player.end() || *was != it.value())
            pl[it.key()] = it.value();
    }
    for (auto it = b.player.begin(); it != b.player.end(); ++it)
        if (!cur.player.contains(it.key()))
            pl[it.key()] = nullptr;
    if (!pl.empty())
        out["pl"] = std::move(pl);
    if (base == nullptr || cur.market != b.market)
        out["mk"] = cur.market;
    if (base == nullptr || cur.belts != b.belts)
        out["bt"] = cur.belts;
    if (base == nullptr || cur.offers != b.offers)
        out["mo"] = cur.offers;
    if (base == nullptr || cur.active != b.active)
        out["ma"] = cur.active;

    json ents = json::array();
    for (const auto& kv : cur.ents)
    {
        const auto was = b.ents.find(kv.first);
        if (was == b.ents.end())
        {
            json e = kv.second->j;
            e["i"] = kv.first;
            ents.push_back(std::move(e));
            continue;
        }
        if (was->second == kv.second)
            continue;  // the very state that was sent: a far entity between refreshes
        const json& o = was->second->j;
        const json& n = kv.second->j;
        if (o == n)
            continue;
        json e = json::object();
        e["i"] = kv.first;
        for (auto it = n.begin(); it != n.end(); ++it)
        {
            const auto old = o.find(it.key());
            if (old != o.end() && *old == it.value())
                continue;
            if (it.key() == "p" && old != o.end())
                e["dp"] =
                    json::array({ it.value()[0].get<long long>() - (*old)[0].get<long long>(),
                                  it.value()[1].get<long long>() - (*old)[1].get<long long>() });
            else
                e[it.key()] = it.value();
        }
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!n.contains(it.key()))
                e[it.key()] = nullptr;
        ents.push_back(std::move(e));
    }
    if (!ents.empty())
        out["ents"] = std::move(ents);

    json rm = json::array();
    for (const auto& kv : b.ents)
        if (cur.ents.count(kv.first) == 0)
            rm.push_back(kv.first);
    if (!rm.empty())
        out["rm"] = std::move(rm);
}

// Merges `delta`'s fields into `obj`: a null removes one, anything else replaces it.
void MergeFields(json& obj, const json& delta)
{
    for (auto it = delta.begin(); it != delta.end(); ++it)
        if (it.value().is_null())
            obj.erase(it.key());
        else
            obj[it.key()] = it.value();
}

bool IsIntPair(const json& j)
{
    return j.is_array() && j.size() == 2 && j[0].is_number_integer() && j[1].is_number_integer();
}

// `base` (none: an empty state) with message `m` applied, into `out`. False for a message
// that does not fit its base -- a step for an entity that has no position to step from.
bool ApplyDelta(const SnapshotState* base, const json& m, SnapshotState& out)
{
    if (base != nullptr)
        out = *base;
    out.sys = TextOf(m, "sys");
    if (m.contains("pl"))
    {
        if (!m["pl"].is_object())
            return false;
        MergeFields(out.player, m["pl"]);
    }
    const std::pair<const char*, json*> lists[] = {
        { "mk", &out.market }, { "bt", &out.belts }, { "mo", &out.offers }, { "ma", &out.active }
    };
    for (const auto& l : lists)
        if (m.contains(l.first))
        {
            if (!m[l.first].is_array())
                return false;
            *l.second = m[l.first];
        }
    if (m.contains("rm"))
    {
        if (!m["rm"].is_array())
            return false;
        for (const json& id : m["rm"])
            if (id.is_number_integer())
                out.ents.erase(id.get<int>());
    }
    if (m.contains("ents"))
    {
        if (!m["ents"].is_array())
            return false;
        for (const json& e : m["ents"])
        {
            if (!e.is_object() || !e.contains("i") || !e["i"].is_number_integer())
                return false;
            const int  id = e["i"].get<int>();
            auto       w = std::make_shared<EntityWire>();
            const auto was = out.ents.find(id);
            if (was != out.ents.end())
                w->j = was->second->j;
            else
                w->j = json::object();
            json fields = e;
            fields.erase("i");
            if (fields.contains("dp"))
            {
                const json dp = fields["dp"];
                fields.erase("dp");
                if (!IsIntPair(dp) || !w->j.contains("p") || !IsIntPair(w->j["p"]))
                    return false;
                w->j["p"] = json::array({ w->j["p"][0].get<long long>() + dp[0].get<long long>(),
                                          w->j["p"][1].get<long long>() + dp[1].get<long long>() });
            }
            MergeFields(w->j, fields);
            out.ents[id] = std::move(w);
        }
    }
    return true;
}

// What happens once: the shots, the journal and the trade acknowledgements of this message.
void WriteOnce(const Proto::Snapshot& s, json& j)
{
    if (!s.fires.empty())
    {
        json fires = json::array();
        for (const FireEvent& f : s.fires)
        {
            json fj = { { "from", V2(f.from) },
                        { "to", V2(f.to) },
                        { "fac", FacJ(f.shooterFaction) },
                        { "pl", f.targetIsPlayer },
                        { "mine", f.fromPlayer } };
            if (f.quality < 0.995f)  // how well it hit (#619 slice 2); whole is the reference
                fj["q"] = Round2(f.quality);
            fires.push_back(std::move(fj));
        }
        j["fires"] = std::move(fires);
    }
    if (!s.events.empty())
    {
        json evs = json::array();
        for (const Ev::Event& e : s.events)
            evs.push_back({ { "seq", e.seq }, { "kind", (int)e.kind }, { "text", e.text } });
        j["events"] = std::move(evs);
    }
    if (!s.tradeAcks.empty())
    {
        json acks = json::array();
        for (const Proto::TradeAck& a : s.tradeAcks)
            acks.push_back({ { "type", a.type },
                             { "sold", a.sold },
                             { "gross", a.gross },
                             { "rev", a.revenue },
                             { "bought", a.bought },
                             { "cost", a.cost },
                             { "fee", a.fee } });
        j["trade"] = std::move(acks);
    }
}

// The snapshot a state and its message describe.
void ReadSnapshot(const SnapshotState& st, const json& j, Proto::Snapshot& out)
{
    out = Proto::Snapshot{};
    out.systemId = st.sys;
    out.time = Val(j, "time", 0.0);
    ReadPlayer(st.player, out.player);
    for (const auto& kv : st.ents)
        out.entities.push_back(EntityOf(kv.first, kv.second->j));
    ReadMarket(st.market, out);
    ReadBelts(st.belts, out);
    for (const json& mj : st.offers)
        out.missionOffers.push_back(ToMission(mj));
    for (const json& mj : st.active)
        out.missionActive.push_back(ToMission(mj));

    if (j.contains("fires") && j["fires"].is_array())
        for (const json& fj : j["fires"])
        {
            FireEvent f;
            f.from = ToV2(Val(fj, "from", json::array()));
            f.to = ToV2(Val(fj, "to", json::array()));
            f.shooterFaction = ToFac(Val(fj, "fac", json()));
            f.targetIsPlayer = Val(fj, "pl", false);
            f.fromPlayer = Val(fj, "mine", false);
            f.quality = Val(fj, "q", 1.0f);
            out.fires.push_back(f);
        }
    if (j.contains("events") && j["events"].is_array())
        for (const json& ej : j["events"])
        {
            Ev::Event e;
            e.seq = Val(ej, "seq", 0);
            e.kind = (Ev::Kind)Val(ej, "kind", 0);
            e.text = Val(ej, "text", std::string());
            out.events.push_back(std::move(e));
        }
    if (j.contains("trade") && j["trade"].is_array())
        for (const json& aj : j["trade"])
        {
            Proto::TradeAck a;
            a.type = Val(aj, "type", 0);
            a.sold = Val(aj, "sold", 0);
            a.gross = Val(aj, "gross", 0.0);
            a.revenue = Val(aj, "rev", 0.0);
            a.bought = Val(aj, "bought", 0);
            a.cost = Val(aj, "cost", 0.0);
            a.fee = Val(aj, "fee", 0.0);
            out.tradeAcks.push_back(a);
        }
}

// Where a new far entity's refresh falls in the interval, so that a system's worth of them
// arriving at once are not all refreshed in the same snapshot every second after.
double Stagger(int id)
{
    const double golden = 0.6180339887498949;
    const double x = (double)(unsigned)id * golden;
    return x - std::floor(x);
}
}  // namespace

namespace Proto
{

std::string EncodeSnapshot(const Snapshot& s)
{
    json j;
    Stamp(j, "snap");
    j["sys"] = s.systemId;
    j["time"] = s.time;
    WriteDelta(nullptr, *StateOf(s), j);
    WriteOnce(s, j);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeSnapshot(const std::string& s, Snapshot& out)
{
    json j;
    if (!OpenEnvelope(s, j) || j.contains("b"))
        return false;
    try
    {
        SnapshotState st;
        if (!ApplyDelta(nullptr, j, st))
            return false;
        Snapshot snap;
        ReadSnapshot(st, j, snap);
        out = std::move(snap);
        return true;
    }
    catch (const json::exception&)
    {
        return false;  // a field of the wrong type: the message is broken, not the client
    }
}

std::string EncodeAck(const Ack& a)
{
    json j;
    Stamp(j, "ack");
    j["n"] = a.snapshot;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeAck(const std::string& s, Ack& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "ack")
        return false;
    const long long n = IntOf(j, "n", -1);
    if (n < 0 || n > 2147483647LL)
        return false;
    out.snapshot = (int)n;
    return true;
}

// Read by the server from anyone: every field is what it must be, clamped, or the report is
// refused. The strings are cut short; what is logged from them is the logger's to make safe.
static std::string PerfText(const json& j, const char* key)
{
    std::string t = TextOf(j, key);
    if (t.size() > 120)
        t.resize(120);
    return t;
}

std::string EncodePerfReport(const PerfReport& r)
{
    json j;
    Stamp(j, "perf");
    j["gpu"] = { r.renderer, r.vendor, r.version };
    j["res"] = { r.width, r.height };
    j["look"] = r.builtLook;
    j["treat"] = r.treatment;
    j["theme"] = r.theme;
    j["n"] = r.frames;
    json cpu = json::array(), gpu = json::array();
    for (int p = 0; p < PerfReport::PHASES; p++)
        for (int k = 0; k < PerfReport::STATS; k++)
        {
            cpu.push_back(r.cpu[p][k]);
            gpu.push_back(r.gpu[p][k]);
        }
    j["cpu"] = cpu;
    if (r.hasGpu)
        j["gms"] = gpu;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodePerfReport(const std::string& s, PerfReport& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "perf")
        return false;
    try
    {
        constexpr int N = PerfReport::PHASES * PerfReport::STATS;
        auto          read = [&](const char* key, int (*dst)[PerfReport::STATS])
        {
            if (!j.contains(key) || !j[key].is_array() || (int)j[key].size() != N)
                return false;
            for (int i = 0; i < N; i++)
            {
                if (!j[key][(size_t)i].is_number_integer())
                    return false;
                const long long v = j[key][(size_t)i].get<long long>();
                dst[i / PerfReport::STATS][i % PerfReport::STATS] =
                    (int)std::max(0LL, std::min(v, 6000000LL));  // a minute is a bound
            }
            return true;
        };
        PerfReport r;
        if (!j.contains("gpu") || !j["gpu"].is_array() || j["gpu"].size() != 3)
            return false;
        auto str = [&](size_t i)
        {
            const json& e = j["gpu"][i];
            std::string t = e.is_string() ? e.get<std::string>() : std::string();
            if (t.size() > 120)
                t.resize(120);
            return t;
        };
        r.renderer = str(0);
        r.vendor = str(1);
        r.version = str(2);
        if (!j.contains("res") || !j["res"].is_array() || j["res"].size() != 2)
            return false;
        r.width = j["res"][0].is_number_integer()
                      ? (int)std::clamp(j["res"][0].get<long long>(), 0LL, 100000LL)
                      : 0;
        r.height = j["res"][1].is_number_integer()
                       ? (int)std::clamp(j["res"][1].get<long long>(), 0LL, 100000LL)
                       : 0;
        r.builtLook = (int)std::clamp(IntOf(j, "look", 0), 0LL, 4LL);
        r.treatment = j.contains("treat") && j["treat"].is_boolean() && j["treat"].get<bool>();
        r.theme = PerfText(j, "theme");
        r.frames = (int)std::clamp(IntOf(j, "n", 0), 0LL, 1000000LL);
        if (!read("cpu", r.cpu))
            return false;
        r.hasGpu = j.contains("gms");
        if (r.hasGpu && !read("gms", r.gpu))
            return false;
        out = r;
        return true;
    }
    catch (const json::exception&)
    {
        return false;
    }
}

std::string PerfLogLine(const std::string& pilot, const PerfReport& r)
{
    auto clean = [](const std::string& in)
    {
        std::string out;
        for (unsigned char c : in)
            out += (c < 0x20 || c == 0x7f || c == '"' || c == '\\') ? '?' : (char)c;
        return out;
    };
    static const char* const NAMES[PerfReport::PHASES] = { "update", "world",   "treatment",
                                                           "hud",    "present", "total" };
    char                     buf[160];
    std::string line = "perf: " + clean(pilot) + " gpu=\"" + clean(r.renderer) + "\" vendor=\"" +
                       clean(r.vendor) + "\" driver=\"" + clean(r.version) + "\"";
    std::snprintf(buf, sizeof buf, " res=%dx%d look=%d treat=%d theme=\"", r.width, r.height,
                  r.builtLook, r.treatment ? 1 : 0);
    line += buf;
    line += clean(r.theme);
    std::snprintf(buf, sizeof buf, "\" frames=%d", r.frames);
    line += buf;
    for (int p = 0; p < PerfReport::PHASES; p++)
    {
        std::snprintf(buf, sizeof buf, " %s=%.2f/%.2f/%.2f", NAMES[p], r.cpu[p][0] / 100.0,
                      r.cpu[p][1] / 100.0, r.cpu[p][2] / 100.0);
        line += buf;
        if (r.hasGpu)
        {
            std::snprintf(buf, sizeof buf, "(gpu %.2f/%.2f/%.2f)", r.gpu[p][0] / 100.0,
                          r.gpu[p][1] / 100.0, r.gpu[p][2] / 100.0);
            line += buf;
        }
    }
    return line;
}

// Whether two entities have the same wire form: every field WireOf reads.
static bool SameWire(const EntitySnapshot& a, const EntitySnapshot& b)
{
    return a.kind == b.kind && a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.heading == b.heading &&
           a.size == b.size && a.faction == b.faction && a.role == b.role &&
           a.hullFrac == b.hullFrac && a.armourFrac == b.armourFrac &&
           a.shieldFrac == b.shieldFrac && a.vel.x == b.vel.x && a.vel.y == b.vel.y &&
           a.ore == b.ore && a.cargo == b.cargo && a.cargoAmount == b.cargoAmount &&
           a.name == b.name && a.design == b.design && a.livery == b.livery &&
           a.criminal == b.criminal && a.securityStatus == b.securityStatus;
}

std::shared_ptr<const EntityWire> WireCache::Of(const EntitySnapshot& e, float grid)
{
    Held& h = held_[{ e.id, grid }];
    if (!h.wire || !SameWire(h.from, e))
    {
        h.from = e;
        h.wire = std::make_shared<EntityWire>(WireOf(e, grid));
    }
    h.used = true;
    return h.wire;
}

bool WireCache::Sweep()
{
    for (auto it = held_.begin(); it != held_.end();)
        if (!it->second.used)
            it = held_.erase(it);
        else
        {
            it->second.used = false;
            ++it;
        }
    return !held_.empty();
}

std::string SnapshotSender::Encode(const Snapshot& s, const std::set<int>& relevant,
                                   WireCache* wires)
{
    const auto wireOf = [wires](const EntitySnapshot& e, float grid)
    {
        return wires != nullptr ? wires->Of(e, grid)
                                : std::shared_ptr<const EntityWire>(
                                      std::make_shared<EntityWire>(WireOf(e, grid)));
    };
    auto cur = std::make_shared<SnapshotState>();
    cur->sys = s.systemId;
    cur->player = PlayerJson(s.player);
    cur->market = MarketJson(s);
    cur->belts = BeltsJson(s);
    cur->offers = MissionsJson(s.missionOffers);
    cur->active = MissionsJson(s.missionActive);

    // The area of interest: what is relevant, then the nearest within the radius, up to the
    // cap. Everything else is on the far list.
    const Vector2                      me = s.player.pos;
    std::set<int>                      nearIds;
    std::vector<std::pair<float, int>> inRange;
    const float                        r2 = interest_.nearRadius * interest_.nearRadius;
    for (const EntitySnapshot& e : s.entities)
    {
        const float dx = e.pos.x - me.x, dy = e.pos.y - me.y;
        const float d2 = dx * dx + dy * dy;
        if (relevant.count(e.id) != 0)
            nearIds.insert(e.id);
        else if (d2 <= r2)
            inRange.push_back({ d2, e.id });
    }
    std::sort(inRange.begin(), inRange.end());
    for (const auto& c : inRange)
        if ((int)nearIds.size() < interest_.nearCap)
            nearIds.insert(c.second);

    std::map<int, Far> far;
    for (const EntitySnapshot& e : s.entities)
    {
        if (nearIds.count(e.id) != 0)
        {
            cur->ents[e.id] = wireOf(e, 0.0f);
            continue;
        }
        const auto held = far_.find(e.id);
        if (held != far_.end() && s.time >= held->second.at &&
            s.time - held->second.at < interest_.farRefresh)
        {
            cur->ents[e.id] = held->second.wire;
            far[e.id] = held->second;
            continue;
        }
        Far f;
        f.wire = wireOf(e, interest_.farGrid);
        f.at = s.time;
        if (held == far_.end())
            f.at -= Stagger(e.id) * interest_.farRefresh;
        cur->ents[e.id] = f.wire;
        far[e.id] = f;
    }
    far_ = std::move(far);

    std::shared_ptr<const SnapshotState> base;
    const auto                           b = sent_.find(acked_);
    if (b != sent_.end() && b->second->sys == cur->sys)
        base = b->second;  // a state from another system is no base: everything changed
    lastBase_ = base ? acked_ : 0;

    const int n = ++next_;
    json      j;
    Stamp(j, "snap");
    j["n"] = n;
    if (base)
        j["b"] = acked_;
    j["sys"] = s.systemId;
    j["time"] = s.time;
    WriteDelta(base.get(), *cur, j);
    WriteOnce(s, j);

    sent_[n] = std::move(cur);
    while (sent_.size() > HELD)
        sent_.erase(sent_.begin());
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool SnapshotSender::Due(double now)
{
    if (Unacknowledged() >= STALL_AFTER && now - lastDue_ < STALLED_INTERVAL)
        return false;
    lastDue_ = now;
    return true;
}

void SnapshotSender::Acknowledge(int n)
{
    if (n > acked_ && n <= next_)
        acked_ = n;
}

bool SnapshotReceiver::Decode(const std::string& msg, Snapshot& out)
{
    json j;
    if (!OpenEnvelope(msg, j) || TypeOf(j) != "snap")
        return false;
    try
    {
        std::shared_ptr<const SnapshotState> base;
        if (j.contains("b"))
        {
            const auto it = held_.find((int)IntOf(j, "b", 0));
            if (it == held_.end())
                return false;  // not held: wait for the whole one the server will send
            base = it->second;
        }
        auto st = std::make_shared<SnapshotState>();
        if (!ApplyDelta(base.get(), j, *st))
            return false;
        Snapshot snap;
        ReadSnapshot(*st, j, snap);
        const long long n = IntOf(j, "n", 0);
        if (n > 0 && n <= 2147483647LL)
        {
            held_[(int)n] = std::move(st);
            if ((int)n > latest_)
                latest_ = (int)n;
            // Twice what the server holds: it never names a base older than its own window.
            while (held_.size() > 2 * SnapshotSender::HELD)
                held_.erase(held_.begin());
        }
        out = std::move(snap);
        return true;
    }
    catch (const json::exception&)
    {
        return false;
    }
}

std::string EncodeLayout(const SystemLayout& s)
{
    json j;
    Stamp(j, "layout");
    j["sys"] = s.systemId;
    j["rev"] = s.rev;
    j["ents"] = EntityLayoutsJson(s.entities);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeLayout(const std::string& s, SystemLayout& out)
{
    json j;
    if (!OpenEnvelope(s, j))
        return false;

    out.systemId = Val(j, "sys", std::string());
    out.rev = Val(j, "rev", 0);
    out.entities = ToEntityLayouts(j, "ents");
    return true;
}

std::string EncodeLayoutDelta(const LayoutDelta& d)
{
    json j;
    Stamp(j, "ldelta");
    j["sys"] = d.systemId;
    j["rev"] = d.rev;
    j["add"] = EntityLayoutsJson(d.added);
    j["chg"] = EntityLayoutsJson(d.changed);
    j["rem"] = d.removed;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeLayoutDelta(const std::string& s, LayoutDelta& out)
{
    json j;
    if (!OpenEnvelope(s, j) || Val(j, "t", std::string()) != "ldelta")
        return false;

    out = LayoutDelta{};
    out.systemId = Val(j, "sys", std::string());
    out.rev = Val(j, "rev", 0);
    out.added = ToEntityLayouts(j, "add");
    out.changed = ToEntityLayouts(j, "chg");
    if (j.contains("rem") && j["rem"].is_array())
        for (const json& r : j["rem"])
            if (r.is_number_integer())
                out.removed.push_back(r.get<int>());
    return true;
}

std::string EncodeDesignDef(const DesignDef& d)
{
    json j;
    Stamp(j, "design");
    j["design"] = Ships::ToJson(d.design);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeDesignDef(const std::string& s, DesignDef& out)
{
    json j;
    if (!OpenEnvelope(s, j) || Val(j, "t", std::string()) != "design" || !j.contains("design"))
        return false;
    Ships::Design d;
    std::string   why;
    if (!Ships::FromJson(j["design"], d, why))
        return false;
    // A player design's id is what it is; one that says otherwise is not that design.
    if (!Ships::IsPlayerDesign(d.id) || Ships::ContentId(d) != d.id)
        return false;
    out.design = std::move(d);
    return true;
}

void LayoutMirror::Reset(const SystemLayout& lay)
{
    systemId = lay.systemId;
    rev = lay.rev;
    byId.clear();
    for (const EntityLayout& el : lay.entities)
        byId[el.id] = el;
}

bool ForViewer(std::vector<EntityLayout>& v, const ReadsOwner& reads)
{
    bool cut = false;
    for (EntityLayout& e : v)
    {
        if (!e.owner.empty() && reads && reads(e.owner))
            continue;
        if (e.defence.players.empty() && e.defence.factions.empty())
            continue;
        e.defence.players.clear();
        e.defence.factions.clear();
        cut = true;
    }
    return cut;
}

bool ForViewer(SystemLayout& lay, const ReadsOwner& reads)
{
    return ForViewer(lay.entities, reads);
}

bool ForViewer(LayoutDelta& d, const ReadsOwner& reads)
{
    const bool added = ForViewer(d.added, reads);
    const bool changed = ForViewer(d.changed, reads);
    return added || changed;
}

namespace
{
ReadsOwner Only(const std::string& viewer)
{
    return [viewer](const std::string& owner) { return !viewer.empty() && owner == viewer; };
}
}  // namespace

bool ForViewer(std::vector<EntityLayout>& v, const std::string& viewer)
{
    return ForViewer(v, Only(viewer));
}

bool ForViewer(SystemLayout& lay, const std::string& viewer)
{
    return ForViewer(lay.entities, Only(viewer));
}

bool ForViewer(LayoutDelta& d, const std::string& viewer)
{
    return ForViewer(d, Only(viewer));
}

bool OwnsPrivate(const LayoutDelta& d, const ReadsOwner& reads)
{
    if (!reads)
        return false;
    for (const std::vector<EntityLayout>* list : { &d.added, &d.changed })
        for (const EntityLayout& e : *list)
            if (!e.owner.empty() && (!e.defence.players.empty() || !e.defence.factions.empty()) &&
                reads(e.owner))
                return true;
    return false;
}

bool OwnsPrivate(const LayoutDelta& d, const std::string& account)
{
    return OwnsPrivate(d, Only(account));
}

bool LayoutMirror::Apply(const LayoutDelta& d)
{
    if (d.systemId != systemId || d.rev <= rev)
        return false;
    // Replaces before removals: an object added and removed again since the last delta is
    // only in `removed`, but a client that already had it from a layout must lose it.
    for (const EntityLayout& el : d.added)
        byId[el.id] = el;
    for (const EntityLayout& el : d.changed)
        byId[el.id] = el;
    for (int id : d.removed)
        byId.erase(id);
    rev = d.rev;
    return true;
}

FactionList RegistryMessage()
{
    FactionList out;
    for (FactionId f : Factions::All())
    {
        FactionDef d = Factions::Def(f);
        d.temperament = Temperament{};  // how it acts is the server's business
        out.factions.push_back(std::move(d));
    }
    for (FactionId a : Factions::All())
        for (FactionId b : Factions::All())
            if (a < b && Factions::Relation(a, b) != Stance::Neutral)
                out.relations.push_back(
                    { Factions::Id(a), Factions::Id(b), Factions::Relation(a, b) });
    return out;
}

void ApplyFactions(const FactionList& list)
{
    for (const FactionDef& d : list.factions)
        Factions::Add(d);
    for (const FactionRelation& r : list.relations)
    {
        FactionId a, b;
        if (Factions::Find(r.a, a) && Factions::Find(r.b, b))
            Factions::SetRelation(a, b, r.stance);
    }
}

std::string EncodeFactions(const FactionList& f)
{
    json j;
    Stamp(j, "factions");
    json list = json::array();
    for (const FactionDef& d : f.factions)
        list.push_back({ { "id", d.id },
                         { "name", d.name },
                         { "color", json::array({ d.color.r, d.color.g, d.color.b }) },
                         { "lawful", d.lawful },
                         { "kind", d.kind } });
    j["factions"] = std::move(list);
    json rel = json::array();
    for (const FactionRelation& r : f.relations)
        rel.push_back(json::array({ r.a, r.b, Factions::StanceName(r.stance) }));
    j["relations"] = std::move(rel);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeFactions(const std::string& s, FactionList& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "factions")
        return false;
    out = FactionList{};
    const auto list = j.find("factions");
    if (list != j.end() && list->is_array())
        for (const json& o : *list)
        {
            if (!o.is_object())
                continue;
            FactionDef d;
            d.id = TextOf(o, "id");
            if (d.id.empty())
                continue;
            d.name = TextOf(o, "name");
            if (d.name.empty())
                d.name = d.id;
            d.kind = TextOf(o, "kind");
            const auto lawful = o.find("lawful");
            d.lawful = lawful == o.end() || !lawful->is_boolean() || lawful->get<bool>();
            const auto c = o.find("color");
            if (c != o.end() && c->is_array() && c->size() >= 3 && (*c)[0].is_number_integer() &&
                (*c)[1].is_number_integer() && (*c)[2].is_number_integer())
                d.color = Color{ (unsigned char)std::clamp((*c)[0].get<int>(), 0, 255),
                                 (unsigned char)std::clamp((*c)[1].get<int>(), 0, 255),
                                 (unsigned char)std::clamp((*c)[2].get<int>(), 0, 255), 255 };
            out.factions.push_back(std::move(d));
        }
    const auto rel = j.find("relations");
    if (rel != j.end() && rel->is_array())
        for (const json& r : *rel)
        {
            FactionRelation e;
            if (!r.is_array() || r.size() != 3 || !r[0].is_string() || !r[1].is_string() ||
                !r[2].is_string() || !Factions::ParseStance(r[2].get<std::string>(), e.stance))
                continue;
            e.a = r[0].get<std::string>();
            e.b = r[1].get<std::string>();
            out.relations.push_back(std::move(e));
        }
    return true;
}

std::string EncodeGalaxy(const GalaxyState& s)
{
    json j;
    Stamp(j, "galaxy");
    json sys = json::array();
    for (const GalaxySystemStat& g : s.systems)
    {
        json gj = { { "id", g.id },
                    { "sec", g.security },
                    { "pir", g.pirates },
                    { "prosp", g.prosperity },
                    { "ctrl", FacJ(g.controller) },
                    { "claim", g.claimed } };
        if (!g.holder.empty())
            gj["hold"] = { g.holder, g.holderTicker, g.holderName };
        if (g.fee >= 0.0f)
            gj["fee"] = g.fee;
        if (g.front)
            gj["front"] = true;
        if (g.chartPrice > 0)
            gj["chart"] = { g.chartPrice, g.chartWhat };
        if (!g.licenceBy.empty())
            gj["lic"] = { g.licenceBy, g.licenceRent };
        if (!g.fits.empty())
            gj["fits"] = g.fits;
        sys.push_back(std::move(gj));
    }
    j["sys"] = sys;
    j["news"] = s.events;
    if (s.chartBuyer)
        j["buyer"] = { { "fac", FacJ(s.chartFaction) }, { "treasury", s.chartTreasury } };
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeGalaxy(const std::string& s, GalaxyState& out)
{
    json j;
    if (!OpenEnvelope(s, j))
        return false;

    out.systems.clear();
    if (j.contains("sys") && j["sys"].is_array())
        for (const json& gj : j["sys"])
        {
            GalaxySystemStat g;
            g.id = Val(gj, "id", std::string());
            g.security = Val(gj, "sec", 0.5f);
            g.pirates = Val(gj, "pir", 0);
            g.prosperity = Val(gj, "prosp", 0.5f);
            g.controller = ToFac(Val(gj, "ctrl", json()));
            g.claimed = Val(gj, "claim", false);
            const auto hold = gj.find("hold");
            if (hold != gj.end() && hold->is_array() && hold->size() == 3 &&
                (*hold)[0].is_string() && (*hold)[1].is_string() && (*hold)[2].is_string())
            {
                g.holder = (*hold)[0].get<std::string>();
                g.holderTicker = (*hold)[1].get<std::string>();
                g.holderName = (*hold)[2].get<std::string>();
            }
            const auto fee = gj.find("fee");
            if (fee != gj.end() && fee->is_number() && fee->get<double>() >= 0.0 &&
                fee->get<double>() <= 1.0)
                g.fee = fee->get<float>();
            g.front = Val(gj, "front", false);
            const auto chart = gj.find("chart");
            if (chart != gj.end() && chart->is_array() && chart->size() == 2 &&
                (*chart)[0].is_number_integer() && (*chart)[0].get<long long>() > 0 &&
                (*chart)[0].get<long long>() < 1000000000LL && (*chart)[1].is_string())
            {
                g.chartPrice = (*chart)[0].get<int>();
                g.chartWhat = (*chart)[1].get<std::string>();
            }
            const auto lic = gj.find("lic");
            if (lic != gj.end() && lic->is_array() && lic->size() == 2 && (*lic)[0].is_string() &&
                (*lic)[1].is_number())
            {
                g.licenceBy = (*lic)[0].get<std::string>();
                g.licenceRent = (*lic)[1].get<double>();
            }
            g.fits = Val(gj, "fits", std::string());
            out.systems.push_back(g);
        }
    out.events = Val(j, "news", std::vector<std::string>{});
    out.chartBuyer = false;
    const auto buyer = j.find("buyer");
    if (buyer != j.end() && buyer->is_object())
    {
        out.chartBuyer = true;
        out.chartFaction = ToFac(buyer->value("fac", json()));
        const auto t = buyer->find("treasury");
        out.chartTreasury =
            t != buyer->end() && t->is_number() ? std::max(0.0, t->get<double>()) : 0.0;
    }
    return true;
}

std::string EncodeUniverse(const WorldLoader::Universe& u)
{
    json j;
    Stamp(j, "universe");
    json sys = json::array();
    for (const WorldLoader::SystemInfo& si : u.systems)
    {
        sys.push_back({ { "id", si.id },
                        { "name", si.name },
                        { "pos", V2(si.mapPos) },
                        { "sec", si.security },
                        { "owner", si.owner },
                        { "charted", si.charted },
                        { "desig", si.designation },
                        { "found", si.discoverer },
                        { "known", si.knownBy },
                        { "chartedBy", si.chartedBy } });
        // The observed layer (#431 slice 14), only where there is one.
        if (si.observed.Observed())
            sys.back()["seen"] = WorldLoader::ToJson(si.observed);
        if (si.observedLive)
            sys.back()["live"] = true;
        if (si.drifted)  // cut off, or in the archive (#431 slice 15)
            sys.back()["drifted"] = true;
        if (si.nativeNamed)  // its name is its people's (#513)
            sys.back()["nat"] = true;
    }
    json links = json::array();
    for (const WorldLoader::SystemLink& l : u.links)
        if (l.kind.empty())
            links.push_back(json::array({ l.a, l.b }));
        else  // a roaming hole the pilot found (#342 S9): when it closes, and what it lets by
            links.push_back(json::array({ l.a, l.b, l.kind, l.closesAt, l.maxMass }));
    j["sys"] = sys;
    j["links"] = links;
    j["start"] = u.startId;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeUniverse(const std::string& s, WorldLoader::Universe& out)
{
    json j;
    if (!OpenEnvelope(s, j) || Val(j, "t", std::string()) != "universe")
        return false;

    out = WorldLoader::Universe{};
    if (j.contains("sys") && j["sys"].is_array())
        for (const json& sj : j["sys"])
        {
            if (!sj.is_object())
                continue;
            WorldLoader::SystemInfo si;
            si.id = Val(sj, "id", std::string());
            si.name = Val(sj, "name", std::string());
            si.mapPos = ToV2(Val(sj, "pos", json::array()));
            si.security = Val(sj, "sec", 0.5f);
            si.owner = Val(sj, "owner", std::string());
            si.charted = Val(sj, "charted", true);
            si.designation = Val(sj, "desig", std::string());
            si.discoverer = Val(sj, "found", std::string());
            si.knownBy = Val(sj, "known", std::string());
            si.chartedBy = Val(sj, "chartedBy", std::string());
            si.observed = WorldLoader::SightingFrom(Val(sj, "seen", json()));
            si.observedLive = Val(sj, "live", false);
            si.drifted = Val(sj, "drifted", false);
            si.nativeNamed = Val(sj, "nat", false);
            out.systems.push_back(si);
        }
    if (j.contains("links") && j["links"].is_array())
        for (const json& lj : j["links"])
            if (lj.is_array() && lj.size() >= 2 && lj[0].is_string() && lj[1].is_string())
            {
                WorldLoader::SystemLink l{ lj[0].get<std::string>(), lj[1].get<std::string>() };
                if (lj.size() >= 5 && lj[2].is_string() && lj[3].is_number() && lj[4].is_number())
                {
                    l.kind = lj[2].get<std::string>();
                    l.closesAt = lj[3].get<double>();
                    l.maxMass = lj[4].get<float>();
                }
                out.links.push_back(std::move(l));
            }
    out.startId = Val(j, "start", std::string());
    return true;
}

// --- Chat (#347) ---------------------------------------------------------------------------
// A say is read by the server from anyone, so every field is read as what it must be or
// not at all -- a number where the text should be is an empty line, not an exception.

std::string EncodeChatSay(const ChatSay& c)
{
    json j;
    Stamp(j, "say");
    if (!c.to.empty())
        j["to"] = c.to;
    if (!c.channel.empty())
        j["ch"] = c.channel;
    j["text"] = c.text;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeChatSay(const std::string& s, ChatSay& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "say")
        return false;
    out.to = TextOf(j, "to");
    out.text = TextOf(j, "text");
    out.channel = TextOf(j, "ch");
    return true;
}

std::string EncodeChatLines(const ChatLines& c)
{
    json j;
    Stamp(j, "chat");
    json lines = json::array();
    for (const ChatLine& l : c.lines)
    {
        json lj = { { "ch", l.channel }, { "text", l.text }, { "at", l.at } };
        if (!l.from.empty())
            lj["from"] = l.from;
        if (!l.to.empty())
            lj["to"] = l.to;
        if (!l.system.empty())
            lj["sys"] = l.system;
        if (!l.corp.empty())
            lj["corp"] = l.corp;
        if (l.history)
            lj["old"] = true;
        lines.push_back(std::move(lj));
    }
    j["lines"] = std::move(lines);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeChatLines(const std::string& s, ChatLines& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "chat")
        return false;
    out = ChatLines{};
    const auto lines = j.find("lines");
    if (lines == j.end() || !lines->is_array())
        return true;
    for (const json& lj : *lines)
    {
        if (!lj.is_object())
            continue;
        ChatLine l;
        l.channel = TextOf(lj, "ch");
        l.from = TextOf(lj, "from");
        l.to = TextOf(lj, "to");
        l.system = TextOf(lj, "sys");
        l.corp = TextOf(lj, "corp");
        l.text = TextOf(lj, "text");
        const auto at = lj.find("at");
        l.at = at != lj.end() && at->is_number_integer() ? at->get<long long>() : 0;
        const auto old = lj.find("old");
        l.history = old != lj.end() && old->is_boolean() && old->get<bool>();
        if (!l.channel.empty())
            out.lines.push_back(std::move(l));
    }
    return true;
}

std::string EncodeChatMembers(const ChatMembers& m)
{
    json j;
    Stamp(j, "members");
    j["sys"] = m.system;
    j["pilots"] = m.pilots;
    // Only when anyone in local is in a corporation, and then one per pilot.
    for (const std::string& c : m.corps)
        if (!c.empty())
        {
            j["corps"] = m.corps;
            break;
        }
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeChatMembers(const std::string& s, ChatMembers& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "members")
        return false;
    out = ChatMembers{};
    out.system = TextOf(j, "sys");
    const auto pilots = j.find("pilots");
    if (pilots != j.end() && pilots->is_array())
        for (const json& p : *pilots)
            if (p.is_string())
                out.pilots.push_back(p.get<std::string>());
    const auto corps = j.find("corps");
    if (corps != j.end() && corps->is_array())
        for (const json& c : *corps)
            out.corps.push_back(c.is_string() ? c.get<std::string>() : std::string());
    out.corps.resize(out.pilots.size());  // one per pilot, whatever was sent
    return true;
}

// --- Corporations (#347) -------------------------------------------------------------------

std::string CorpView::RoleOf(const std::string& pilot) const
{
    for (const CorpMember& m : members)
        if (m.pilot == pilot)
            return m.role;
    return std::string();
}

std::string EncodeCorpAct(const CorpAct& a)
{
    json j;
    Stamp(j, "corp");
    j["verb"] = a.verb;
    if (!a.name.empty())
        j["name"] = a.name;
    if (!a.ticker.empty())
        j["ticker"] = a.ticker;
    if (!a.pilot.empty())
        j["pilot"] = a.pilot;
    if (!a.role.empty())
        j["role"] = a.role;
    if (!a.value.empty())
        j["value"] = a.value;
    if (!a.system.empty())
        j["system"] = a.system;
    if (!a.design.empty())
        j["design"] = a.design;
    if (!a.engage.empty())
        j["engage"] = a.engage;
    if (!a.threshold.empty())
        j["threshold"] = a.threshold;
    if (!a.allow.empty())
        j["allow"] = a.allow;
    if (!a.right.empty())
        j["right"] = a.right;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeCorpAct(const std::string& s, CorpAct& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "corp")
        return false;
    out = CorpAct{};
    out.verb = TextOf(j, "verb");
    out.name = TextOf(j, "name");
    out.ticker = TextOf(j, "ticker");
    out.pilot = TextOf(j, "pilot");
    out.role = TextOf(j, "role");
    out.value = TextOf(j, "value");
    out.system = TextOf(j, "system");
    out.design = TextOf(j, "design");
    out.engage = TextOf(j, "engage");
    out.threshold = TextOf(j, "threshold");
    out.allow = TextOf(j, "allow");
    out.right = TextOf(j, "right");
    return !out.verb.empty();
}

std::string EncodeCorpView(const CorpView& v)
{
    json j;
    Stamp(j, "corpview");
    if (!v.id.empty())
    {
        j["id"] = v.id;
        j["name"] = v.name;
        j["ticker"] = v.ticker;
        j["founded"] = v.founded;
        json members = json::array();
        for (const CorpMember& m : v.members)
            members.push_back({ { "pilot", m.pilot }, { "role", m.role }, { "on", m.online } });
        j["members"] = std::move(members);
        j["treasury"] = v.treasury;
        if (!v.ledger.empty())
        {
            json ledger = json::array();
            for (const LedgerLine& l : v.ledger)
                ledger.push_back({ { "at", l.at },
                                   { "kind", l.kind },
                                   { "who", l.who },
                                   { "note", l.note },
                                   { "amount", l.amount },
                                   { "count", l.count } });
            j["ledger"] = std::move(ledger);
        }
        j["tax"] = v.tax;
        j["docking"] = v.docking;
        if (!v.holds.empty())
            j["holds"] = v.holds;
        if (!v.police.empty())
            j["police"] = v.police;
        if (!v.patrols.empty())
        {
            json patrols = json::array();
            for (const PatrolView& p : v.patrols)
                patrols.push_back({ { "system", p.system },
                                    { "systemName", p.systemName },
                                    { "ships", p.ships },
                                    { "present", p.present },
                                    { "design", p.design },
                                    { "engage", p.engage },
                                    { "threshold", p.threshold },
                                    { "allow", p.allow },
                                    { "upkeep", p.upkeep } });
            j["patrols"] = std::move(patrols);
        }
        if (!v.enemies.empty())
        {
            json enemies = json::array();
            for (const EnemyView& e : v.enemies)
                enemies.push_back({ { "kind", e.kind }, { "id", e.id }, { "name", e.name } });
            j["enemies"] = std::move(enemies);
        }
    }
    if (!v.offices.empty())
    {
        json offices = json::array();
        for (const OfficeView& o : v.offices)
            offices.push_back({ { "system", o.system },
                                { "station", o.station },
                                { "rent", o.rent },
                                { "periodDays", o.periodDays },
                                { "until", o.until },
                                { "state", o.state },
                                { "held", o.held },
                                { "units", o.units } });
        j["offices"] = std::move(offices);
    }
    // A pilot in no corporation holds licences of their own (#509).
    if (!v.licences.empty())
    {
        json licences = json::array();
        for (const LicenceView& l : v.licences)
            licences.push_back(LicenceJson(l));
        j["licences"] = std::move(licences);
    }
    if (!v.invites.empty())
    {
        json invites = json::array();
        for (const CorpInvite& i : v.invites)
            invites.push_back(
                { { "name", i.name }, { "ticker", i.ticker }, { "by", i.by }, { "at", i.at } });
        j["invites"] = std::move(invites);
    }
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool DecodeCorpView(const std::string& s, CorpView& out)
{
    json j;
    if (!OpenEnvelope(s, j) || TypeOf(j) != "corpview")
        return false;
    out = CorpView{};
    out.id = TextOf(j, "id");
    out.name = TextOf(j, "name");
    out.ticker = TextOf(j, "ticker");
    const auto founded = j.find("founded");
    out.founded =
        founded != j.end() && founded->is_number_integer() ? founded->get<long long>() : 0;
    const auto members = j.find("members");
    if (members != j.end() && members->is_array())
        for (const json& mj : *members)
        {
            if (!mj.is_object())
                continue;
            CorpMember m;
            m.pilot = TextOf(mj, "pilot");
            m.role = TextOf(mj, "role");
            const auto on = mj.find("on");
            m.online = on != mj.end() && on->is_boolean() && on->get<bool>();
            if (!m.pilot.empty())
                out.members.push_back(std::move(m));
        }
    const auto treasury = j.find("treasury");
    out.treasury = treasury != j.end() && treasury->is_number() ? treasury->get<double>() : 0.0;
    const auto ledger = j.find("ledger");
    if (ledger != j.end() && ledger->is_array())
        for (const json& lj : *ledger)
            if (lj.is_object())
            {
                LedgerLine l;
                l.at = lj.value("at", 0LL);
                l.kind = TextOf(lj, "kind");
                l.who = TextOf(lj, "who");
                l.note = TextOf(lj, "note");
                l.amount = lj.value("amount", 0.0);
                l.count = lj.value("count", 1);
                if (!l.kind.empty())
                    out.ledger.push_back(std::move(l));
            }
    const auto tax = j.find("tax");
    out.tax = tax != j.end() && tax->is_number() ? tax->get<float>() : 0.0f;
    if (!TextOf(j, "docking").empty())
        out.docking = TextOf(j, "docking");
    const auto holds = j.find("holds");
    if (holds != j.end() && holds->is_array())
        for (const json& h : *holds)
            if (h.is_string())
                out.holds.push_back(h.get<std::string>());
    const auto licences = j.find("licences");
    if (licences != j.end() && licences->is_array())
        for (const json& l : *licences)
            if (l.is_object())
                out.licences.push_back(LicenceFrom(l));
    const auto offices = j.find("offices");
    if (offices != j.end() && offices->is_array())
        for (const json& oj : *offices)
            if (oj.is_object())
            {
                OfficeView o;
                o.system = TextOf(oj, "system");
                o.station = TextOf(oj, "station");
                o.rent = Val(oj, "rent", 0.0);
                o.periodDays = Val(oj, "periodDays", 7.0);
                o.until = Val(oj, "until", 0.0);
                o.state = TextOf(oj, "state");
                o.held = Val(oj, "held", 0);
                o.units = Val(oj, "units", 0);
                if (!o.system.empty())
                    out.offices.push_back(std::move(o));
            }
    const auto police = j.find("police");
    if (police != j.end() && police->is_object())
        for (auto it = police->begin(); it != police->end(); ++it)
            if (it.value().is_number() && it.value().get<double>() > 0.0)
                out.police[it.key()] = it.value().get<double>();
    const auto patrols = j.find("patrols");
    if (patrols != j.end() && patrols->is_array())
        for (const json& pj : *patrols)
            if (pj.is_object())
            {
                PatrolView p;
                p.system = TextOf(pj, "system");
                p.systemName = TextOf(pj, "systemName");
                p.ships = Val(pj, "ships", 0);
                p.present = Val(pj, "present", 0.0f);
                p.design = TextOf(pj, "design");
                p.engage = TextOf(pj, "engage");
                p.threshold = Val(pj, "threshold", 0.0f);
                p.allow = TextOf(pj, "allow");
                p.upkeep = Val(pj, "upkeep", 0.0);
                if (!p.system.empty())
                    out.patrols.push_back(std::move(p));
            }
    const auto enemies = j.find("enemies");
    if (enemies != j.end() && enemies->is_array())
        for (const json& ej : *enemies)
            if (ej.is_object())
            {
                EnemyView e{ TextOf(ej, "kind"), TextOf(ej, "id"), TextOf(ej, "name") };
                if (!e.id.empty())
                    out.enemies.push_back(std::move(e));
            }
    const auto invites = j.find("invites");
    if (invites != j.end() && invites->is_array())
        for (const json& ij : *invites)
        {
            if (!ij.is_object())
                continue;
            CorpInvite i;
            i.name = TextOf(ij, "name");
            i.ticker = TextOf(ij, "ticker");
            i.by = TextOf(ij, "by");
            const auto at = ij.find("at");
            i.at = at != ij.end() && at->is_number_integer() ? at->get<long long>() : 0;
            if (!i.ticker.empty())
                out.invites.push_back(std::move(i));
        }
    return true;
}

std::string MessageType(const std::string& s)
{
    json j = json::parse(s, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return std::string();
    return TypeOf(j);
}

int MessageVersion(const std::string& s)
{
    json j = json::parse(s, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return 0;
    return VersionOf(j);
}

// The name an object goes by in the completed snapshot. The layout carries a wreck's name and
// whether it has been searched apart (#38), so a client building a Derelict from it does not
// say "(searched)" twice; everything that reads a snapshot gets the name a player would see.
static std::string ShownName(const EntityLayout& l)
{
    return l.kind == EntityKind::Derelict ? Derelict::DisplayName(l.name, l.looted) : l.name;
}

// What a wreck holds and what is left of a belt: the layout's and the snapshot's word on
// things the entity list does not carry.
static void CompleteHolds(EntitySnapshot& e, const EntityLayout& l, const Snapshot& s)
{
    if (l.kind == EntityKind::Derelict)
        e.holds = l.holds;
    if (l.kind == EntityKind::Field)
    {
        if (const Archetype* a = Archetypes::Find(l.archetype))
        {
            e.phase = a->phase;
            e.stage = a->stage.empty() ? a->phase : a->stage;
            if (a->phase == "arriving" && l.completesAt > s.time)
                e.arrivesIn = l.completesAt - s.time;
        }
        for (const Snapshot::BeltOre& b : s.belts)
            if (b.id == l.id)
            {
                e.oreLeft = b.ore;
                e.oreMax = b.max;
                e.oreCap = b.cap;
            }
    }
}

void CompleteFromLayout(Snapshot& s, const std::map<int, EntityLayout>& layout)
{
    std::map<int, bool> present;
    for (EntitySnapshot& e : s.entities)
    {
        present[e.id] = true;
        auto it = layout.find(e.id);
        if (it == layout.end())
            continue;  // an NPC or another player: nothing static to fill in
        const EntityLayout& l = it->second;
        if (e.name.empty())
            e.name = ShownName(l);
        if (e.size == 0.0f)
            e.size = l.size;
        if (e.faction == Factions::Unaffiliated())
            e.faction = l.faction;
        if (e.ore == -1)
            e.ore = l.resource;
        CompleteHolds(e, l, s);
    }

    // Anything in the layout that the snapshot did not mention is standing exactly where
    // it was standing when the layout was sent -- a station, a gate, a belt (#97). It is
    // rebuilt here rather than sent, because sending it again every tick was describing a
    // world that had not changed.
    for (const auto& kv : layout)
    {
        if (present.count(kv.first))
            continue;
        const EntityLayout& l = kv.second;
        EntitySnapshot      e;
        e.id = l.id;
        e.kind = l.kind;
        e.pos = l.pos;
        e.size = l.size;
        e.name = ShownName(l);
        e.faction = l.faction;
        e.ore = l.resource;
        CompleteHolds(e, l, s);
        s.entities.push_back(std::move(e));
    }
}

}  // namespace Proto
