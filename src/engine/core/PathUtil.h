#pragma once

#include <filesystem>
#include <string>

// Where a narrow string meets std::filesystem.
//
// Every path the game gets as text -- raylib's GetApplicationDirectory(), argv, a folder typed
// on the command line -- is bytes in the Windows ANSI code page. MinGW's std::filesystem::path
// converts a narrow string to wide through a codecvt that rejects those bytes the moment they
// are not ASCII, and *throws*, also from path(str) before any error_code could help; `.string()`
// on a wide path with such letters throws the same way. A pilot who unpacks the game under a
// folder named in Cyrillic therefore died at start. Anything that turns text into a path, or a
// path into text for fopen/raylib, goes through these two and never throws.
namespace PathUtil
{
// The path a narrow (ANSI code page, else UTF-8) string names. Elsewhere, the string as it is.
std::filesystem::path ToPath(const std::string& narrow);

// The narrow string for a path, in the code page fopen and raylib read; characters the page
// cannot hold come out as '?'. Backslashes are kept.
std::string ToNarrow(const std::filesystem::path& p);

// The same with forward slashes only, like path::generic_string().
std::string ToNarrowGeneric(const std::filesystem::path& p);
}  // namespace PathUtil
