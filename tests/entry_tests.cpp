#include <doctest/doctest.h>
#include "core/ServerList.h"
#include "temp_dir.h"

#include <fstream>
#include <nlohmann/json.hpp>

TEST_CASE("A pasted endpoint follows the same IPv4 and pilot rules as direct connect")
{
    Entry::Server entry{ "192.0.2.14:65535", "50800", "Alice_42" };
    CHECK_FALSE(entry.Valid());
    Entry::SplitAddress(entry);
    CHECK(entry.Valid());
    CHECK(entry.host == "192.0.2.14");
    CHECK(entry.port == "65535");
    for (const auto* bad : { "", "host", "127.1", "127.0.0.256", "127.00.0.1", "1..2.3",
                             "1.2.3.4.5", "::1", "1.2.3.4." })
        CHECK_FALSE(Entry::ValidHost(bad));
    for (const auto* bad : { "", "0", "-1", "65536", "1.2", "12345678901234567" })
        CHECK_FALSE(Entry::ValidPort(bad));
    entry.pilot = "two names";
    CHECK_FALSE(entry.Valid());
}

TEST_CASE("A remembered connection is a pilot and server, never a credential")
{
    TempDir           temp;
    const auto        file = temp.Path("servers.json");
    Entry::ServerList list;
    CHECK(list.Load(file));
    list.Remember({ "192.0.2.10", "50800", "Alice" });
    list.Remember({ "192.0.2.10", "50800", "bob" });
    list.Remember({ "192.0.2.10", "50800", "alice" });
    list.Remember({ "127.0.0.1", "61234", "alice", true });
    REQUIRE(list.Items().size() == 3);
    REQUIRE(list.Save(file));
    std::ifstream input(file);
    const auto    data = nlohmann::json::parse(input);
    input.close();
    CHECK(data[0].size() == 2);
    CHECK(!data[0].contains("port"));
    CHECK(!data[0].contains("host"));
    CHECK(data[1].size() == 4);
    Entry::ServerList again;
    REQUIRE(again.Load(file));
    REQUIRE(again.Items().size() == 3);
    CHECK(again.Items().front().local);
    again.Forget(0);
    CHECK(again.Items().front().pilot == "alice");
    CHECK(again.Items().back().pilot == "bob");
    for (int i = 1; i <= 30; ++i)
        again.Remember({ "192.0.2.11", std::to_string(i), "alice" });
    CHECK(again.Items().size() == Entry::ServerList::limit);
    std::ofstream(file) << "[{\"local\":\"bad\"}]";
    CHECK_FALSE(again.Load(file));
    CHECK(again.Items().size() == Entry::ServerList::limit);
}
