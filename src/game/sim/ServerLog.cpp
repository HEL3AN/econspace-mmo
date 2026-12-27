#include "sim/ServerLog.h"

#include "core/PathUtil.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <vector>

namespace Log
{
namespace
{

std::mutex g_lock;
bool       g_stamped = false;
bool       g_atLineStart = true;  // of the stamped stream: one, since it is all stderr
// The day's file (#400): its folder, the name it was opened under, and where it is in a line.
std::string g_fileDir;
std::string g_fileName;
FILE*       g_file = nullptr;
bool        g_fileAtLineStart = true;
uintmax_t   g_dailyBytes = DAILY_LOG_BYTES;
uintmax_t   g_bytesLeft = 0;
int64_t     g_retryAt = 0;
bool        g_capturing = false;
std::string g_captured;

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm): exact for any day, and
// free of gmtime, which is not thread-safe on one platform and named differently on the other.
void CivilFromDays(int64_t z, int& y, unsigned& m, unsigned& d)
{
    z += 719468;
    const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t  yy = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = (int)(yy + (m <= 2 ? 1 : 0));
}

std::string Format(const char* fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    const int n = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    if (n <= 0)
        return std::string();
    std::vector<char> buf((size_t)n + 1);
    std::vsnprintf(buf.data(), buf.size(), fmt, args);
    return std::string(buf.data(), (size_t)n);
}

int64_t NowMillis()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

// Already under the log lock. Warn on stderr directly, never through the failing file or
// into a command's captured answer. A full day stays closed until its UTC date changes.
void PauseFile(const std::string& stamp, int64_t retryAt)
{
    if (g_file != nullptr)
        std::fclose(g_file);
    g_file = nullptr;
    g_retryAt = retryAt;
    if (g_stamped && !g_atLineStart)
        std::fputc('\n', stderr);
    g_atLineStart = true;
    std::fprintf(stderr, "%s WARNING: %s %s\n", stamp.c_str(), g_fileName.c_str(),
                 retryAt ? "could not be written. Retrying in one minute."
                         : "reached its daily size limit. File logging resumes at midnight UTC.");
    std::fflush(stderr);
}

// Under the lock. A new day is a new file, opened when its first line is written.
void WriteFile(const std::string& text, int64_t at, const std::string& stamp)
{
    if (g_fileDir.empty())
        return;
    const std::string name = FileName(at);
    if (name != g_fileName || (g_retryAt != 0 && at >= g_retryAt))
    {
        if (g_file != nullptr)
            std::fclose(g_file);
        g_fileName = name;
        g_retryAt = 0;
        const std::string path = g_fileDir + name;
        g_file = std::fopen(path.c_str(), "ab");
        // Check the existing size once per open, including after a partial write (#675).
        std::error_code ec;
        const uintmax_t used = std::filesystem::file_size(PathUtil::ToPath(path), ec);
        if (g_file == nullptr || ec)
        {
            PauseFile(stamp, at + 60000);
            return;
        }
        g_bytesLeft = g_dailyBytes - std::min(g_dailyBytes, used);
        g_fileAtLineStart = true;
    }
    if (g_file == nullptr)
        return;
    const std::string out = StampLines(text, stamp, g_fileAtLineStart);
    if (out.size() > g_bytesLeft)
    {
        PauseFile(stamp, 0);  // leave the last message whole, even for multibyte text
        return;
    }
    if (std::fwrite(out.data(), 1, out.size(), g_file) != out.size() || std::fflush(g_file) != 0)
    {
        PauseFile(stamp, at + 60000);
        return;
    }
    g_bytesLeft -= out.size();
}

void Write(bool error, const std::string& text)
{
    std::lock_guard<std::mutex> g(g_lock);
    if (g_capturing)
        g_captured += text;
    const int64_t     at = NowMillis();
    const std::string stamp = IsoTime(at);
    WriteFile(text, at, stamp);
    if (g_stamped)
    {
        const std::string out = StampLines(text, stamp, g_atLineStart);
        std::fwrite(out.data(), 1, out.size(), stderr);
        std::fflush(stderr);
        return;
    }
    FILE* f = error ? stderr : stdout;
    std::fwrite(text.data(), 1, text.size(), f);
    std::fflush(f);
}

}  // namespace

std::string IsoTime(int64_t unixMillis)
{
    int64_t secs = unixMillis / 1000;
    int     ms = (int)(unixMillis % 1000);
    if (ms < 0)
    {
        ms += 1000;
        secs -= 1;
    }
    int64_t days = secs / 86400;
    int64_t rem = secs % 86400;
    if (rem < 0)
    {
        rem += 86400;
        days -= 1;
    }
    int      y = 0;
    unsigned m = 0, d = 0;
    CivilFromDays(days, y, m, d);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ", y, m, d,
                  (int)(rem / 3600), (int)(rem / 60 % 60), (int)(rem % 60), ms);
    return buf;
}

std::string Now()
{
    return IsoTime(NowMillis());
}

std::string FileName(int64_t unixMillis)
{
    return "server-" + IsoTime(unixMillis).substr(0, 10) + ".log";
}

bool SetFileDir(const std::string& dir, uintmax_t dailyBytes)
{
    std::lock_guard<std::mutex> g(g_lock);
    if (g_file != nullptr)
        std::fclose(g_file);
    g_file = nullptr;
    g_fileName.clear();
    g_fileDir.clear();
    g_dailyBytes = dailyBytes;
    g_retryAt = 0;
    if (dir.empty())
        return true;
    std::error_code ec;
    std::filesystem::create_directories(PathUtil::ToPath(dir), ec);
    if (ec)
        return false;
    g_fileDir = dir;
    if (g_fileDir.back() != '/' && g_fileDir.back() != '\\')
        g_fileDir += '/';
    return true;
}

void BeginCapture()
{
    std::lock_guard<std::mutex> g(g_lock);
    g_capturing = true;
    g_captured.clear();
}

std::string EndCapture()
{
    std::lock_guard<std::mutex> g(g_lock);
    g_capturing = false;
    std::string out;
    out.swap(g_captured);
    return out;
}

std::string StampLines(const std::string& text, const std::string& stamp, bool& atLineStart)
{
    std::string out;
    out.reserve(text.size() + stamp.size() + 1);
    for (const char c : text)
    {
        if (atLineStart)
        {
            out += stamp;
            out += ' ';
            atLineStart = false;
        }
        out += c;
        if (c == '\n')
            atLineStart = true;
    }
    return out;
}

void SetStamped(bool on)
{
    std::lock_guard<std::mutex> g(g_lock);
    g_stamped = on;
    g_atLineStart = true;
}

bool Stamped()
{
    std::lock_guard<std::mutex> g(g_lock);
    return g_stamped;
}

void VPrintf(bool error, const char* fmt, va_list args)
{
    Write(error, Format(fmt, args));
}

void Printf(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    VPrintf(false, fmt, args);
    va_end(args);
}

void Errorf(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    VPrintf(true, fmt, args);
    va_end(args);
}

void Metrics::ReportAccepted(double uptime, bool flush)
{
    if (accepted_ == 0 || (!flush && uptime < nextReport_))
        return;
    if (accepted_ == 1)
        Printf("Client connected; waiting for hello.\n");
    else
        Printf("Accepted %llu connections.\n", accepted_);
    accepted_ = 0;
    nextReport_ = uptime + 10.0;
}

void Metrics::Tick(double ms)
{
    ticks_++;
    tickSum_ += ms;
    tickMax_ = std::max(tickMax_, ms);
}

std::string Metrics::Line(int players, int connections, int hotSystems, double seconds)
{
    const double out = std::max(0.0, sent_ - sentAtLast_);
    char         buf[256];
    std::snprintf(buf, sizeof buf,
                  "metrics: %d player(s), %d connection(s), %d hot system(s); tick %.2f ms mean, "
                  "%.2f ms max over %d; out %.1f KB (%.1f KB/s)",
                  players, connections, hotSystems, ticks_ > 0 ? tickSum_ / ticks_ : 0.0, tickMax_,
                  ticks_, out / 1024.0, seconds > 0.0 ? out / 1024.0 / seconds : 0.0);
    ticks_ = 0;
    tickSum_ = 0.0;
    tickMax_ = 0.0;
    sentAtLast_ = sent_;
    return buf;
}

}  // namespace Log
