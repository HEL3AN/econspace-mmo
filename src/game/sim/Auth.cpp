#include "sim/Auth.h"

#include "core/DataDir.h"
#include "core/Version.h"
#include "net/OsRandom.h"
#include "sim/Compat.h"
#include "sim/Protocol.h"

#include <picosha2.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace Auth
{
namespace
{

// How many times the secret is re-hashed before it is stored. It costs a client a fraction
// of a second per login -- this file is always compiled optimized, see CMakeLists.txt;
// unoptimized it took seconds -- and multiplies the work of guessing offline by the same
// factor. The number is part of the stored format: changing it invalidates every existing
// account, so it moves only with a migration.
constexpr int STRETCH_ROUNDS = 100000;

// Random bytes for a salt or a nonce, from the operating system (#351). There is no weaker
// fallback: a server that cannot get randomness must not hand out nonces that only look
// random -- which is exactly what the clock-and-mt19937 version did on a MinGW whose
// random_device was a fixed sequence.
std::string RandomHex(int bytes)
{
    std::vector<unsigned char> raw((size_t)bytes);
    if (!Net::OsRandom(raw.data(), raw.size()))
    {
        std::fprintf(stderr, "FATAL: the operating system's random generator failed; no login "
                             "can be made safe without it.\n");
        std::abort();
    }
    static const char* hex = "0123456789abcdef";
    std::string        out;
    out.reserve(raw.size() * 2);
    for (const unsigned char b : raw)
    {
        out.push_back(hex[(b >> 4) & 0xF]);
        out.push_back(hex[b & 0xF]);
    }
    return out;
}

}  // namespace

std::string Sha256Hex(const std::string& data)
{
    return picosha2::hash256_hex_string(data);
}

std::string MakeSalt()
{
    return RandomHex(16);
}

std::string MakeNonce()
{
    return RandomHex(16);
}

std::string Stored(const std::string& salt, const std::string& secret)
{
    std::string h = Sha256Hex(salt + ":" + secret);
    for (int i = 0; i < STRETCH_ROUNDS; i++)
        h = Sha256Hex(h);
    return h;
}

std::string Proof(const std::string& nonce, const std::string& stored)
{
    // Cheap on purpose: the stretching has already happened, and this runs once per
    // connection on both sides.
    return Sha256Hex(nonce + ":" + stored);
}

bool ClientHandshake(ITransport& conn, const std::string& account, const std::string& secret,
                     double timeoutSeconds, std::string& error, const std::string& invite)
{
    Proto::Hello hello;
    hello.account = account;
    hello.invite = invite;
    // What the server checks before it challenges (#400): a client of another build, or one
    // reading other data, is told so instead of playing a game the server is not running.
    hello.build = Version::NUMBER;
    hello.data = Compat::DataHashes(DataDir::Path());
    conn.Send(Proto::EncodeHello(hello));

    const auto       deadline = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds((long long)(timeoutSeconds * 1000.0));
    Proto::Challenge chal;
    bool             got = false;
    std::string      msg;
    while (!got && std::chrono::steady_clock::now() < deadline)
    {
        while (conn.Poll(msg))
        {
            if (Proto::DecodeChallenge(msg, chal))
            {
                got = true;
                break;
            }
            Proto::Bye bye;
            if (Proto::DecodeBye(msg, bye))
            {
                error = bye.reason;
                return false;
            }
            // Anything else this early is a server that does not speak this handshake --
            // a version gap, most likely, which its own check will have reported.
        }
        if (!got)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!got)
    {
        error = "the server did not answer the login";
        return false;
    }

    const std::string stored = Stored(chal.salt, secret);
    Proto::Auth       answer;
    answer.proof = Proof(chal.nonce, stored);
    // Only when the account is being created: this is the value the server will keep, and
    // it is the one message that carries it.
    if (chal.isNew)
        answer.stored = stored;
    conn.Send(Proto::EncodeAuth(answer));
    return true;
}

}  // namespace Auth
