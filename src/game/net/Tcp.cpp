#include "net/Tcp.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace Net
{

// The differences between winsock and Berkeley sockets, in one place (#12). Everything
// below this block is written once and compiles on both.
namespace
{
#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t INVALID_SOCK = INVALID_SOCKET;

int LastError()
{
    return WSAGetLastError();
}
bool WouldBlock(int e)
{
    return e == WSAEWOULDBLOCK;
}
void CloseSocket(socket_t s)
{
    closesocket(s);
}
void SetNonBlocking(socket_t s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
// A non-blocking connect that has started but not finished.
bool ConnectPending(int e)
{
    return e == WSAEWOULDBLOCK;
}
// Windows never raises a signal for writing to a dead socket; send returns an error.
constexpr int SEND_FLAGS = 0;
// Why a connect failed, as the player can act on it (Dial's `why`).
std::string ConnectFailure(int e)
{
    if (e == WSAECONNREFUSED)
        return "the connection was refused: nothing is listening on that port";
    if (e == WSAENETUNREACH || e == WSAEHOSTUNREACH)
        return "that address cannot be reached from this machine";
    if (e == WSAETIMEDOUT)
        return "nothing answered";
    return "the connection failed (error " + std::to_string(e) + ")";
}
#else
using socket_t = int;
constexpr socket_t INVALID_SOCK = -1;

int LastError()
{
    return errno;
}
bool WouldBlock(int e)
{
    // Two names for one condition, and on some platforms two different values.
    return e == EAGAIN || e == EWOULDBLOCK;
}
void CloseSocket(socket_t s)
{
    close(s);
}
bool ConnectPending(int e)
{
    return e == EINPROGRESS;
}
void SetNonBlocking(socket_t s)
{
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
}
std::string ConnectFailure(int e)
{
    if (e == ECONNREFUSED)
        return "the connection was refused: nothing is listening on that port";
    if (e == ENETUNREACH || e == EHOSTUNREACH)
        return "that address cannot be reached from this machine";
    if (e == ETIMEDOUT)
        return "nothing answered";
    return "the connection failed (" + std::string(std::strerror(e)) + ")";
}
// Writing to a socket the peer has closed raises SIGPIPE on POSIX, and the default
// disposition kills the process. A server that dies because one client hung up is not a
// server, so the signal is suppressed per call instead.
#ifdef MSG_NOSIGNAL
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
constexpr int SEND_FLAGS = 0;  // macOS: SO_NOSIGPIPE is set on the socket instead
#endif
#endif
}  // namespace

bool Startup()
{
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;  // nothing to initialize: sockets are just file descriptors
#endif
}

void Shutdown()
{
#ifdef _WIN32
    WSACleanup();
#endif
}

// --- TcpConnection ---------------------------------------------------------

TcpConnection::TcpConnection(unsigned long long sock) : sock_(sock)
{
    socket_t s = (socket_t)sock_;
    SetNonBlocking(s);
    int yes = 1;  // disable Nagle — low latency for realtime
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&yes, sizeof(yes));
#if !defined(_WIN32) && !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char*)&yes, sizeof(yes));  // macOS
#endif
}

TcpConnection::~TcpConnection()
{
    if ((socket_t)sock_ != INVALID_SOCK)
        CloseSocket((socket_t)sock_);
}

void TcpConnection::Send(const std::string& msg)
{
    if (!alive_)
        return;
    // A peer that has stopped reading is a peer we cannot serve. Dropping it is kinder to
    // everyone else than growing a send buffer until the process dies (#14).
    if (outBuf_.size() + msg.size() + 4 > maxBacklog_)
    {
        Fail("send backlog over the cap: the peer stopped reading");
        outBuf_.clear();
        return;
    }
    uint32_t len = htonl((uint32_t)msg.size());
    outBuf_.append((const char*)&len, 4);
    outBuf_.append(msg);
    Pump();
}

void TcpConnection::Pump()
{
    if (!alive_)
        return;
    socket_t s = (socket_t)sock_;

    // Send what's buffered: push as much as the socket accepts; the rest waits.
    while (!outBuf_.empty())
    {
        int n = (int)send(s, outBuf_.data(), (int)outBuf_.size(), SEND_FLAGS);
        if (n > 0)
        {
            outBuf_.erase(0, (size_t)n);
        }
        else if (n == 0)
        {
            Fail("send accepted nothing");
            break;
        }
        else
        {
            const int e = LastError();
            if (WouldBlock(e))
                break;  // socket buffer full — send the rest later
            Fail("send failed (error " + std::to_string(e) + ")");
            break;
        }
    }

    // Receive everything available into inBuf_.
    char buf[4096];
    for (;;)
    {
        int n = (int)recv(s, buf, sizeof(buf), 0);
        if (n > 0)
        {
            // A frame that never completes is still a frame being buffered. Without this
            // a peer can stream bytes under one oversized header until memory runs out.
            const size_t unread = inBuf_.size() - inPos_;
            if (unread + (size_t)n > maxFrame_ + 4)
            {
                Fail("incoming frame over the cap");
                inBuf_.clear();
                inPos_ = 0;
                break;
            }
            // Reclaim a spent prefix only when at least half the buffer is spent or
            // keeping it would put the next read over the cap (#675).
            if (inPos_ != 0 && (inPos_ >= unread || inBuf_.size() + (size_t)n > maxFrame_ + 4))
            {
                inBuf_.erase(0, inPos_);
                inPos_ = 0;
            }
            inBuf_.append(buf, (size_t)n);
        }
        else if (n == 0)
        {
            Fail("peer closed the connection");
            break;
        }
        else
        {
            const int e = LastError();
            if (WouldBlock(e))
                break;  // no data yet
            Fail("recv failed (error " + std::to_string(e) + ")");
            break;
        }
    }
}

void TcpConnection::Fail(const std::string& why)
{
    if (alive_)
        closeReason_ = why;  // the first cause, not whatever failed after it
    alive_ = false;
}

bool TcpConnection::Poll(std::string& out)
{
    // Drain a burst without a socket call per frame, unless a pending send needs a turn.
    if (outBuf_.empty() && TakeFrame(out))
        return true;
    Pump();
    return TakeFrame(out);
}

bool TcpConnection::TakeFrame(std::string& out)
{
    const size_t unread = inBuf_.size() - inPos_;
    if (unread < 4)
        return false;
    uint32_t len;
    std::memcpy(&len, inBuf_.data() + inPos_, 4);
    len = ntohl(len);
    // The length is four bytes the peer chose. Refusing an absurd one is the difference
    // between a dropped connection and a dead server (#14).
    if ((size_t)len > maxFrame_)
    {
        Fail("frame header over the cap (" + std::to_string(len) + " bytes)");
        inBuf_.clear();
        inPos_ = 0;
        return false;
    }
    if (unread - 4 < (size_t)len)
        return false;  // frame hasn't fully arrived yet
    out.assign(inBuf_.data() + inPos_ + 4, (size_t)len);
    inPos_ += 4 + (size_t)len;
    if (inPos_ == inBuf_.size())
    {
        inBuf_.clear();
        inPos_ = 0;
    }
    return true;
}

// --- TcpListener -----------------------------------------------------------

// How many finished handshakes the system may hold before the server accepts them. Four
// was a queue a handful of players reconnecting after a restart would overflow, and a
// connection refused for that reads as a server that is down (#341).
constexpr int LISTEN_BACKLOG = 64;

TcpListener::~TcpListener()
{
    if ((socket_t)sock_ != INVALID_SOCK)
        CloseSocket((socket_t)sock_);
}

bool TcpListener::Listen(unsigned short port, Exposure exposure)
{
    socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCK)
        return false;

    int yes = 1;
#ifdef _WIN32
    // Not SO_REUSEADDR (#341): on Windows that lets a second socket bind a port somebody is
    // already listening on, and connections then go to whichever accepts first. It
    // happened: a test server landed on another server's port and never saw a client. The
    // exclusive option is what POSIX's SO_REUSEADDR already guarantees.
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&yes, sizeof(yes));
#else
    // On POSIX this only lets a restarted server rebind past connections in TIME_WAIT; a
    // port another socket is listening on stays refused.
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#endif

    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(exposure == Exposure::Public ? INADDR_ANY : INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    if (bind(s, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, LISTEN_BACKLOG) != 0)
    {
        CloseSocket(s);
        return false;
    }
    // Port 0 asks the operating system for any free port; read back which one it chose,
    // so a test or a script can listen without guessing at a port nobody holds (#306).
    sockaddr_in bound;
    socklen_t   len = sizeof(bound);
    if (getsockname(s, (sockaddr*)&bound, &len) != 0)
    {
        CloseSocket(s);
        return false;
    }
    port_ = ntohs(bound.sin_port);
    SetNonBlocking(s);
    sock_ = (unsigned long long)s;
    return true;
}

std::unique_ptr<TcpConnection> TcpListener::Accept()
{
    if ((socket_t)sock_ == INVALID_SOCK)
        return nullptr;
    sockaddr_in from;
    socklen_t   len = sizeof(from);
    std::memset(&from, 0, sizeof(from));
    socket_t c = accept((socket_t)sock_, (sockaddr*)&from, &len);
    if (c == INVALID_SOCK)
        return nullptr;
    auto conn = std::make_unique<TcpConnection>((unsigned long long)c);
    char ip[INET_ADDRSTRLEN] = {};
    if (from.sin_family == AF_INET && inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)))
        conn->SetPeerAddress(ip);
    return conn;
}

// --- Dial ------------------------------------------------------------------

std::unique_ptr<TcpConnection> Dial(const std::string& host, unsigned short port,
                                    double timeoutSeconds, std::string* why)
{
    const auto fail = [why](const std::string& reason)
    {
        if (why != nullptr)
            *why = reason;
        return nullptr;
    };
    socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCK)
        return fail("no socket could be opened");

    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
    {
        CloseSocket(s);
        return fail("\"" + host + "\" is not an IPv4 address such as 192.168.1.20");
    }

    // Non-blocking connect, waited on with a deadline. A blocking one leaves the wait to
    // the operating system, and a caller that has promised to give up after N seconds
    // cannot keep that promise from inside a call it does not control.
    SetNonBlocking(s);
    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0)
    {
        const int e = LastError();
        if (!ConnectPending(e))
        {
            CloseSocket(s);
            return fail(ConnectFailure(e));
        }
        fd_set writable, failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s, &writable);
        FD_SET(s, &failed);  // winsock reports a refused connect here, not as writable
        timeval tv;
        tv.tv_sec = (long)timeoutSeconds;
        tv.tv_usec = (long)((timeoutSeconds - (double)tv.tv_sec) * 1e6);
        const int ready = select((int)s + 1, nullptr, &writable, &failed, &tv);
        if (ready == 0)
        {
            CloseSocket(s);
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), "%g", timeoutSeconds);
            return fail(std::string("nothing answered within ") + seconds + " seconds");
        }
        // Refused or unreachable: the socket's own error says which, whichever set it is in.
        int        err = 0;
        socklen_t  len = sizeof(err);
        const bool gotErr = getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &len) == 0;
        if (ready < 0 || !gotErr || err != 0 || !FD_ISSET(s, &writable))
        {
            CloseSocket(s);
            return fail(err != 0 ? ConnectFailure(err)
                                 : ConnectFailure(ready < 0 ? LastError() : 0));
        }
    }
    return std::make_unique<TcpConnection>((unsigned long long)s);
}

}  // namespace Net
