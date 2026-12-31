#pragma once

#include <string>
#include <vector>

namespace Entry
{
// The complete set of values eligible for persistence. The port of a private child
// process only lives for one launch and is never part of its identity.
struct Server
{
    std::string host;
    std::string port = "50800";
    std::string pilot;
    bool        local = false;

    std::string Address() const;
    bool        Valid() const;
    bool        SamePilot(const Server& other) const;
};

// Normalize a pasted IPv4:port before validation, leaving incomplete edits untouched.
void SplitAddress(Server& server);
bool ValidHost(const std::string& value);
bool ValidPort(const std::string& value);

class ServerList
{
public:
    static constexpr int       limit = 8;
    const std::vector<Server>& Items() const { return items_; }
    void                       Remember(const Server& server);
    void                       Forget(int index);
    bool                       Load(const std::string& path);
    bool                       Save(const std::string& path) const;

private:
    std::vector<Server> items_;
};
}  // namespace Entry
