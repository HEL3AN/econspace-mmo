// TCP transport test: a command (client→server) and a snapshot (server→client)
// round-trip over real sockets on the 127.0.0.1 loopback with framing. This used
// to be econserver tcptest.
#include "doctest/doctest.h"

#include "net/Tcp.h"
#include "sim/Protocol.h"

#include "raw_socket.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

// Big-endian on the wire, written out here so this file needs no winsock of its own.
static std::string FrameHeader(uint32_t n)
{
    return { (char)((n >> 24) & 0xFF), (char)((n >> 16) & 0xFF), (char)((n >> 8) & 0xFF),
             (char)(n & 0xFF) };
}

TEST_CASE("TCP transport round-trips command and snapshot over loopback")
{
    REQUIRE(Net::Startup());
    Net::TcpListener listener;
    REQUIRE(listener.Listen(0));  // any free port: a fixed one may be in use (#306)
    const unsigned short port = listener.Port();
    REQUIRE(port != 0);

    std::unique_ptr<Net::TcpConnection> client = Net::Dial("127.0.0.1", port);
    REQUIRE(client);

    std::unique_ptr<Net::TcpConnection> server;
    for (int i = 0; i < 1000 && !server; i++)
        server = listener.Accept();
    REQUIRE(server);

    // Client → server.
    Proto::Command c;
    c.thrust = true;
    c.targetId = 42;
    client->Send(Proto::EncodeCommand(c));

    std::string    msg;
    Proto::Command rc;
    bool           got = false;
    for (int i = 0; i < 100000 && !got; i++)
    {
        client->Poll(msg);
        if (server->Poll(msg))
            got = Proto::DecodeCommand(msg, rc);
    }
    REQUIRE(got);
    CHECK(rc.thrust);
    CHECK(rc.targetId == 42);

    // Server → client.
    Proto::Snapshot s;
    s.systemId = "core";
    s.player.hull = 80.0f;
    server->Send(Proto::EncodeSnapshot(s));

    Proto::Snapshot rs;
    bool            gotSnap = false;
    for (int i = 0; i < 100000 && !gotSnap; i++)
    {
        server->Poll(msg);
        if (client->Poll(msg))
            gotSnap = Proto::DecodeSnapshot(msg, rs);
    }
    REQUIRE(gotSnap);
    CHECK(rs.systemId == "core");

    Net::Shutdown();
}

TEST_CASE("a burst of small frames leaves a partial frame intact at the read offset (#675)")
{
    REQUIRE(Net::Startup());
    Net::TcpListener listener;
    REQUIRE(listener.Listen(0));
    const unsigned long long raw = RawSocket::Connect(listener.Port());
    REQUIRE(raw != 0);
    std::unique_ptr<Net::TcpConnection> server;
    for (int i = 0; i < 100000 && !server; ++i)
        server = listener.Accept();
    REQUIRE(server);
    constexpr uint32_t cap = 8192;
    server->SetLimits(cap, Net::TcpConnection::SERVER_MAX_SEND_BACKLOG);

    std::string burst;
    for (int i = 0; i < 1024; ++i)
    {
        const std::string msg = std::to_string(i);
        burst += FrameHeader((uint32_t)msg.size()) + msg;
    }
    burst += FrameHeader(0);
    burst += FrameHeader(cap).substr(0, 2);
    REQUIRE(RawSocket::Send(raw, burst));

    std::string out;
    auto        next = [&](const std::string& expected)
    {
        bool got = false;
        for (int i = 0; i < 100000 && !got; ++i)
            got = server->Poll(out);
        REQUIRE(got);
        REQUIRE(out == expected);
    };
    for (int i = 0; i < 1024; ++i)
        next(std::to_string(i));
    next("");
    CHECK_FALSE(server->Poll(out));

    SUBCASE("only unread bytes count against the cap")
    {
        const std::string body(cap, 'x');
        REQUIRE(RawSocket::Send(raw, FrameHeader(cap).substr(2) + body.substr(0, cap / 2)));
        CHECK_FALSE(server->Poll(out));
        REQUIRE(RawSocket::Send(raw, body.substr(cap / 2)));
        next(body);
        CHECK_FALSE(server->Poll(out));
        CHECK(server->Alive());
    }
    SUBCASE("the next header is still checked before its payload arrives")
    {
        REQUIRE(RawSocket::Send(raw, FrameHeader(cap + 1).substr(2)));
        for (int i = 0; i < 100000 && server->Alive(); ++i)
            REQUIRE_FALSE(server->Poll(out));
        CHECK_FALSE(server->Alive());
        CHECK_FALSE(server->Poll(out));
    }
    RawSocket::Close(raw);
}

TEST_CASE("a frame header the peer made up does not become memory the server allocates")
{
    // The four length bytes are chosen by whoever is on the other end, and the port is
    // open to anyone now (#3). Believing one is how a single packet becomes an
    // out-of-memory kill (#14). A raw socket is used deliberately: TcpConnection::Send
    // frames correctly, and a hostile peer would not.
    REQUIRE(Net::Startup());
    Net::TcpListener listener;
    REQUIRE(listener.Listen(0));  // any free port: a fixed one may be in use (#306)
    const unsigned short port = listener.Port();
    REQUIRE(port != 0);

    const unsigned long long raw = RawSocket::Connect(port);
    REQUIRE(raw != 0);

    std::unique_ptr<Net::TcpConnection> server;
    for (int i = 0; i < 100000 && !server; i++)
        server = listener.Accept();
    REQUIRE(server);

    // A frame one byte past the cap: announced, and then never delivered.
    const uint32_t n = (uint32_t)(Net::TcpConnection::MAX_FRAME_BYTES + 1);
    REQUIRE(RawSocket::Send(raw, FrameHeader(n) + "whatever"));

    std::string out;
    for (int i = 0; i < 100000 && server->Alive(); i++)
        server->Poll(out);

    CHECK_FALSE(server->Alive());    // dropped rather than buffered
    CHECK_FALSE(server->Poll(out));  // and nothing was handed up as a message
    CHECK_FALSE(server->CloseReason().empty());
    RawSocket::Close(raw);
}

TEST_CASE("a connection that dies says why")
{
    // A dropped connection that says nothing is what made a hung CI run undiagnosable:
    // the server's log could only say "a client left". The transport knows whether the
    // peer hung up or the socket failed, and keeps that for the log.
    REQUIRE(Net::Startup());
    Net::TcpListener listener;
    REQUIRE(listener.Listen(0));  // any free port: a fixed one may be in use (#306)
    const unsigned short port = listener.Port();
    REQUIRE(port != 0);

    std::unique_ptr<Net::TcpConnection> client = Net::Dial("127.0.0.1", port);
    REQUIRE(client);
    std::unique_ptr<Net::TcpConnection> server;
    for (int i = 0; i < 100000 && !server; i++)
        server = listener.Accept();
    REQUIRE(server);
    CHECK(client->CloseReason().empty());  // nothing to explain while it is alive

    server.reset();  // the peer hangs up
    std::string out;
    for (int i = 0; i < 100000 && client->Alive(); i++)
        client->Poll(out);

    CHECK_FALSE(client->Alive());
    CHECK_FALSE(client->CloseReason().empty());
}

TEST_CASE("dialing a port nobody answers on gives up within its deadline")
{
    // The connect used to block for as long as the operating system chose to wait. A
    // caller's own deadline cannot be kept from inside a call it does not control, so the
    // deadline belongs to Dial itself.
    REQUIRE(Net::Startup());
    // A port the system just handed out and took back: nothing listens there, which a
    // fixed number could not promise on somebody else's machine (#306).
    unsigned short port = 0;
    {
        Net::TcpListener probe;
        REQUIRE(probe.Listen(0));
        port = probe.Port();
    }
    REQUIRE(port != 0);

    const auto                          start = std::chrono::steady_clock::now();
    std::unique_ptr<Net::TcpConnection> c = Net::Dial("127.0.0.1", port, 1.0);
    const double                        took =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    CHECK_FALSE(c);
    CHECK(took < 5.0);
}

TEST_CASE("the server's side of a connection is held to its own, tighter limits (#341)")
{
    REQUIRE(Net::Startup());
    Net::TcpListener listener;
    REQUIRE(listener.Listen(0));
    const unsigned long long raw = RawSocket::Connect(listener.Port());
    REQUIRE(raw != 0);
    std::unique_ptr<Net::TcpConnection> server;
    for (int i = 0; i < 100000 && !server; i++)
        server = listener.Accept();
    REQUIRE(server);
    // Who it is, for the per-address limits.
    CHECK(server->PeerAddress() == "127.0.0.1");

    // 64 KB and one byte: under the default cap, over the server's.
    server->SetLimits(Net::TcpConnection::SERVER_MAX_FRAME_BYTES,
                      Net::TcpConnection::SERVER_MAX_SEND_BACKLOG);
    const uint32_t n = (uint32_t)(Net::TcpConnection::SERVER_MAX_FRAME_BYTES + 1);
    REQUIRE(RawSocket::Send(raw, FrameHeader(n) + "whatever"));
    std::string out;
    for (int i = 0; i < 100000 && server->Alive(); i++)
        server->Poll(out);
    CHECK_FALSE(server->Alive());
    RawSocket::Close(raw);
}

TEST_CASE("a port that is being listened on cannot be taken by a second listener (#341)")
{
    // With SO_REUSEADDR on Windows a second server could bind a port already in use, and
    // connections went to whichever of the two accepted first.
    REQUIRE(Net::Startup());
    Net::TcpListener first;
    REQUIRE(first.Listen(0));
    Net::TcpListener second;
    CHECK_FALSE(second.Listen(first.Port()));
}
