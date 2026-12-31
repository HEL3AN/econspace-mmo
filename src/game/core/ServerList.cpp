#include "core/ServerList.h"

#include "core/PathUtil.h"
#include "sim/Login.h"
#include "sim/SaveFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace Entry
{
namespace
{
bool Decimal(const std::string& s, size_t maxLength, int lo, int hi)
{
    if (s.empty() || s.size() > maxLength || (s.size() > 1 && s.front() == '0'))
        return false;
    int n = 0;
    for (char c : s)
    {
        if (c < '0' || c > '9')
            return false;
        n = n * 10 + (c - '0');
    }
    return n >= lo && n <= hi;
}
}  // namespace

bool ValidHost(const std::string& value)
{
    size_t i = 0;
    for (int part = 0; part < 4; ++part)
    {
        const size_t j = value.find('.', i);
        if ((part == 3) != (j == std::string::npos) || !Decimal(value.substr(i, j - i), 3, 0, 255))
            return false;
        i = j + 1;
    }
    return true;
}

bool ValidPort(const std::string& value)
{
    return Decimal(value, 5, 1, 65535);
}

void SplitAddress(Server& server)
{
    const size_t separator = server.host.find(':');
    if (separator == std::string::npos)
        return;
    const std::string host = server.host.substr(0, separator);
    const std::string port = server.host.substr(separator + 1);
    if (!ValidHost(host) || !ValidPort(port))
        return;
    server.host = host;
    server.port = port;
}

std::string Server::Address() const
{
    return local ? "Local server" : host + ":" + port;
}

bool Server::Valid() const
{
    return (local || (ValidHost(host) && ValidPort(port))) &&
           !Host::CanonicalAccount(pilot).empty();
}

bool Server::SamePilot(const Server& other) const
{
    return Address() == other.Address() &&
           Host::CanonicalAccount(pilot) == Host::CanonicalAccount(other.pilot);
}

void ServerList::Remember(const Server& server)
{
    if (!server.Valid())
        return;
    auto copy = server;
    if (copy.local)
    {
        copy.host.clear();
        copy.port.clear();
    }
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [&](const Server& s) { return s.SamePilot(copy); }),
                 items_.end());
    items_.insert(items_.begin(), copy);
    if (items_.size() > limit)
        items_.pop_back();
}

void ServerList::Forget(int index)
{
    if (index >= 0 && index < static_cast<int>(items_.size()))
        items_.erase(items_.begin() + index);
}

bool ServerList::Save(const std::string& path) const
{
    auto entries = nlohmann::json::array();
    for (const Server& s : items_)
    {
        nlohmann::json entry = { { "pilot", s.pilot }, { "local", s.local } };
        if (!s.local)
        {
            entry["host"] = s.host;
            entry["port"] = s.port;
        }
        entries.push_back(entry);
    }
    return !path.empty() && Save::WriteFileAtomic(path, entries.dump(2), 0);
}

bool ServerList::Load(const std::string& path)
{
    if (path.empty())
        return false;
    const auto    file = PathUtil::ToPath(path);
    std::ifstream stream(file);
    if (!stream)
    {
        std::error_code ec;
        return !std::filesystem::exists(file, ec) && !ec;
    }
    const auto entries = nlohmann::json::parse(stream, nullptr, false);
    if (!entries.is_array() || entries.size() > limit)
        return false;
    ServerList parsed;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it)
    {
        const auto& e = *it;
        if (!e.contains("pilot") || !e.at("pilot").is_string() || !e.contains("local") ||
            !e.at("local").is_boolean())
            return false;
        Server server;
        server.pilot = e.at("pilot").get<std::string>();
        server.local = e.at("local").get<bool>();
        if (!server.local)
        {
            if (!e.contains("host") || !e.at("host").is_string() || !e.contains("port") ||
                !e.at("port").is_string())
                return false;
            server.host = e.at("host").get<std::string>();
            server.port = e.at("port").get<std::string>();
        }
        if (!server.Valid())
            return false;
        parsed.Remember(server);
    }
    items_ = std::move(parsed.items_);
    return true;
}
}  // namespace Entry
