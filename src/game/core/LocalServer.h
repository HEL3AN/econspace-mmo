#pragma once

#include <filesystem>
#include <memory>
#include <string>

// Owns one real econserver for the user's persistent local world. Construct on the
// main thread. Run Start and Stop off the render thread, one operation at a time.
class LocalServer
{
public:
    LocalServer();
    ~LocalServer();
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    bool           Start(std::string& error);
    unsigned short Port() const { return port_; }
    void           Stop();

private:
    struct Child;
    std::filesystem::path  directory_;
    std::unique_ptr<Child> child_;
    unsigned short         port_ = 0;
};
