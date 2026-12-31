#include "core/UserDir.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#endif

namespace UserDir
{
namespace fs = std::filesystem;
namespace
{
fs::path Directory()
{
#ifdef _WIN32
    if (const auto* p = _wgetenv(L"ECONSPACE_USER_DIR"); p && *p)
        return p;
    if (const auto* p = _wgetenv(L"LOCALAPPDATA"); p && *p)
        return fs::path(p) / "EconSpace";
#else
    if (const auto* p = std::getenv("ECONSPACE_USER_DIR"); p && *p)
        return p;
#ifndef __APPLE__
    if (const auto* p = std::getenv("XDG_DATA_HOME"); p && *p == '/')
        return fs::path(p) / "EconSpace";
#endif
    if (const auto* p = std::getenv("HOME"); p && *p)
#ifdef __APPLE__
        return fs::path(p) / "Library/Application Support/EconSpace";
#else
        return fs::path(p) / ".local/share/EconSpace";
#endif
#endif
    return {};
}
}  // namespace

fs::path Path()
{
    const auto dir = Directory();
    if (!dir.is_absolute())
        return {};
    std::error_code ec;
    fs::create_directories(dir, ec);
    return ec ? fs::path{} : dir;
}

void DesktopLog(const char* application)
{
#ifdef _WIN32
    const auto dir = Path();
    if (dir.empty())
        return;
    const auto file = dir / (std::string(application) + ".log");
    // Command-line users still get --version, help and errors in their own console.
    if (_fileno(stderr) < 0 && _fileno(stdout) < 0)
        AttachConsole(ATTACH_PARENT_PROCESS);
    const auto redirect = [&](FILE* stream, DWORD id)
    {
        if (_fileno(stream) >= 0)
            return;
        DWORD      mode = 0;
        const bool console = GetConsoleMode(GetStdHandle(id), &mode) != 0;
        if (_wfreopen(console ? L"CONOUT$" : file.c_str(), L"a", stream))
            std::setvbuf(stream, nullptr, _IONBF, 0);
    };
    redirect(stderr, STD_ERROR_HANDLE);
    redirect(stdout, STD_OUTPUT_HANDLE);
#else
    (void)application;
#endif
}
}  // namespace UserDir
