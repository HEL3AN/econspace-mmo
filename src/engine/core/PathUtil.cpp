#include "core/PathUtil.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// raylib declares functions named like Windows' (CloseWindow, ShowCursor, ...), so this file
// includes only windows.h and never raylib.
#include <windows.h>
#endif

namespace PathUtil
{
#ifdef _WIN32
namespace
{
bool Widen(const std::string& s, UINT page, DWORD flags, std::wstring& out)
{
    if (s.empty())
    {
        out.clear();
        return true;
    }
    const int n = MultiByteToWideChar(page, flags, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0)
        return false;
    out.assign((size_t)n, L'\0');
    return MultiByteToWideChar(page, flags, s.data(), (int)s.size(), out.data(), n) == n;
}
}  // namespace

std::filesystem::path ToPath(const std::string& narrow)
{
    std::wstring wide;
    if (Widen(narrow, CP_ACP, MB_ERR_INVALID_CHARS, wide) ||
        Widen(narrow, CP_UTF8, MB_ERR_INVALID_CHARS, wide) || Widen(narrow, CP_ACP, 0, wide))
        return std::filesystem::path(wide);
    return std::filesystem::path();
}

std::string ToNarrow(const std::filesystem::path& p)
{
    const std::wstring& wide = p.native();
    if (wide.empty())
        return std::string();
    const int n =
        WideCharToMultiByte(CP_ACP, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_ACP, 0, wide.data(), (int)wide.size(), out.data(), n, nullptr, nullptr);
    return out;
}
#else
std::filesystem::path ToPath(const std::string& narrow)
{
    return std::filesystem::path(narrow);
}

std::string ToNarrow(const std::filesystem::path& p)
{
    return p.native();
}
#endif

std::string ToNarrowGeneric(const std::filesystem::path& p)
{
    std::string s = ToNarrow(p);
    for (char& c : s)
        if (c == '\\')
            c = '/';
    return s;
}
}  // namespace PathUtil
