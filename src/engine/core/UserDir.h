#pragma once

#include <filesystem>

// Writable per-user state for desktop applications, even with a read-only installation.
namespace UserDir
{
// Created on demand. An unavailable directory is an error, never a relative path.
std::filesystem::path Path();

// GUI programs launched from Explorer have neither stderr nor stdout. Keep diagnostics
// in the user's directory without taking over pipes and files supplied by a caller.
void DesktopLog(const char* application);
}  // namespace UserDir
