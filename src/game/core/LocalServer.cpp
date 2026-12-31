#include "core/LocalServer.h"

#include "core/DataDir.h"
#include "core/PathUtil.h"
#include "core/UserDir.h"

#include <charconv>
#include <chrono>
#include <future>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

// raylib uses a static buffer. Keep this call on the main thread and its header
// away from windows.h (both declare CloseWindow).
extern "C" const char* GetApplicationDirectory(void);

namespace fs = std::filesystem;
using namespace std::chrono_literals;
namespace
{
// The server's host 0 announcement (#306) is emitted after listen succeeds.
unsigned short ReadyPort(std::string_view line)
{
    constexpr std::string_view marker = "EconSpace server on port ";
    const auto                 at = line.find(marker);
    if (at == line.npos)
        return 0;
    line.remove_prefix(at + marker.size());
    unsigned short port = 0;
    const auto     result = std::from_chars(line.data(), line.data() + line.size(), port);
    if (result.ec != std::errc{})
        return 0;
    line.remove_prefix(result.ptr - line.data());
    return line.find(", this machine only") == 0 ? port : 0;
}

constexpr auto busy = "The local world is already running. Close it in the other game first.";
constexpr auto unwritable = "Cannot write to your local world folder.";
#ifdef _WIN32
constexpr auto binary = "econserver.exe";
struct Handle
{
    HANDLE value = nullptr;
    void   Close()
    {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
        value = nullptr;
    }
    ~Handle() { Close(); }
};
#else
constexpr auto binary = "econserver";
struct Handle
{
    int  value = -1;
    void Close()
    {
        if (value >= 0)
            close(value);
        value = -1;
    }
    ~Handle() { Close(); }
};

// With no terminal even descriptors 0, 1 or 2 can be free. Keep all source
// descriptors above them, close-on-exec except for the three explicit dup2s.
bool Pipe(Handle& reader, Handle& writer)
{
    int pair[2];
#ifdef __linux__
    if (pipe2(pair, O_CLOEXEC) != 0)
#else
    if (pipe(pair) != 0)
#endif
        return false;
    Handle r{ pair[0] }, w{ pair[1] };
    reader.value = fcntl(r.value, F_DUPFD_CLOEXEC, 3);
    writer.value = fcntl(w.value, F_DUPFD_CLOEXEC, 3);
    return reader.value >= 0 && writer.value >= 0;
}
#endif
}  // namespace

struct LocalServer::Child
{
    Handle      input, output;
    std::thread reader;

    // Keep draining stderr after startup so a long session cannot fill the pipe
    // and stall the simulation. The server already maintains capped logs in Local.
    void Read(std::promise<unsigned short> ready)
    {
        char        buffer[4096];
        std::string line;
        bool        waiting = true;
        for (;;)
        {
#ifdef _WIN32
            DWORD count = 0;
            if (!ReadFile(output.value, buffer, sizeof buffer, &count, nullptr) || !count)
                break;
#else
            const auto count = read(output.value, buffer, sizeof buffer);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
#endif
            for (size_t i = 0; waiting && i < (size_t)count; ++i)
            {
                if (buffer[i] == '\n')
                {
                    if (const auto port = ReadyPort(line))
                    {
                        ready.set_value(port);
                        waiting = false;
                    }
                    line.clear();
                }
                else if (line.size() < sizeof buffer)
                    line += buffer[i];
            }
        }
        if (waiting)
            ready.set_value(0);
    }

    // The host inherits the exclusive lock as stdout (its logs go to stderr).
    // Even if the client goes away, a second copy cannot overwrite the same save.
#ifdef _WIN32
    Handle process;

    bool Launch(const fs::path& exe, const fs::path& world, const fs::path& data,
                std::string& error)
    {
        SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
        Handle lock{ CreateFileW((world / "local.lock").c_str(), GENERIC_WRITE, 0, &sa, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr) };
        if (lock.value == INVALID_HANDLE_VALUE)
        {
            error = GetLastError() == ERROR_SHARING_VIOLATION ? busy : unwritable;
            return false;
        }
        Handle commands, logs;
        if (!CreatePipe(&commands.value, &input.value, &sa, 0) ||
            !CreatePipe(&output.value, &logs.value, &sa, 0) ||
            !SetHandleInformation(input.value, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(output.value, HANDLE_FLAG_INHERIT, 0))
            return false;

        // Use the wide working directory so the user's path never passes through
        // narrow argv. A trailing forward slash cannot escape the closing quote.
        if (data.native().find(L'"') != std::wstring::npos)
            return false;
        std::wstring args =
            L"econserver host --parent-stdin 0 --private --open --world . --data \"" +
            data.generic_wstring() + L"\"";

        // Pass only these three handles, even if a launcher gave the game other
        // inheritable resources (including pipes whose readers are waiting for EOF).
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = commands.value;
        startup.StartupInfo.hStdOutput = lock.value;
        startup.StartupInfo.hStdError = logs.value;
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        std::vector<unsigned char> storage(bytes);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!bytes || !InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes))
            return false;
        HANDLE              handles[] = { commands.value, lock.value, logs.value };
        PROCESS_INFORMATION info{};
        const bool          ok =
            UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      handles, sizeof handles, nullptr, nullptr) &&
            CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, world.c_str(),
                           &startup.StartupInfo, &info);
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!ok)
            return false;
        CloseHandle(info.hThread);
        process.value = info.hProcess;
        return true;
    }

    void Shutdown()
    {
        if (!process.value)
            return;
        if (WaitForSingleObject(process.value, 30000) == WAIT_TIMEOUT)
        {
            TerminateProcess(process.value, 1);
            WaitForSingleObject(process.value, INFINITE);
        }
    }
#else
    pid_t pid = -1;

    bool Launch(const fs::path& exe, const fs::path& world, const fs::path& data,
                std::string& error)
    {
        Handle lock{ open((world / "local.lock").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600) };
        if (lock.value < 0 || flock(lock.value, LOCK_EX | LOCK_NB) < 0)
        {
            error = lock.value >= 0 && errno == EWOULDBLOCK ? busy : unwritable;
            return false;
        }
        Handle out{ fcntl(lock.value, F_DUPFD_CLOEXEC, 3) };
        Handle commands, logs;
        if (out.value < 0 || !Pipe(commands, input) || !Pipe(output, logs))
            return false;
        std::string args[] = { exe.native(), "host",    "--parent-stdin", "0",      "--private",
                               "--open",     "--world", world.native(),   "--data", data.native() };
        char*       argv[sizeof args / sizeof args[0] + 1]{};
        size_t      i = 0;
        for (auto& arg : args)
            argv[i++] = arg.data();
        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions) != 0)
            return false;
        pid_t      child;
        const bool ok =
            posix_spawn_file_actions_adddup2(&actions, commands.value, STDIN_FILENO) == 0 &&
            posix_spawn_file_actions_adddup2(&actions, out.value, STDOUT_FILENO) == 0 &&
            posix_spawn_file_actions_adddup2(&actions, logs.value, STDERR_FILENO) == 0 &&
            posix_spawn(&child, exe.c_str(), &actions, nullptr, argv, environ) == 0;
        posix_spawn_file_actions_destroy(&actions);
        if (ok)
            pid = child;
        return ok;
    }

    void Shutdown()
    {
        if (pid <= 0)
            return;
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto result = waitpid(pid, nullptr, WNOHANG);
            if (result == pid || (result < 0 && errno != EINTR))
                return;
            std::this_thread::sleep_for(20ms);
        }
        kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR)
        {
        }
    }
#endif

    ~Child()
    {
        input.Close();  // An EOF only our host can see. Works on client crashes too.
        Shutdown();
        if (reader.joinable())
            reader.join();
    }
};

LocalServer::LocalServer() : directory_(PathUtil::ToPath(GetApplicationDirectory()))
{
    if (!directory_.has_filename())
        directory_ = directory_.parent_path();
}

LocalServer::~LocalServer() = default;

bool LocalServer::Start(std::string& error)
{
    Stop();
    std::error_code ec;
    auto            exe = directory_ / binary;
    if (!fs::is_regular_file(exe, ec) && directory_.filename() == "game")
        exe = directory_.parent_path() / "server" / binary;  // separate build outputs
    if (!exe.is_absolute() || !fs::is_regular_file(exe, ec))
    {
        error = "Local server missing. Install econserver alongside the game.";
        return false;
    }
    const auto user = UserDir::Path();
    const auto world = user / "Local";
    if (!user.empty())
        fs::create_directories(world, ec);
    if (user.empty() || ec)
    {
        error = unwritable;
        return false;
    }
    error = "Could not start the local server.";
    const auto data = fs::absolute(PathUtil::ToPath(DataDir::Path()), ec);
    auto       child = std::make_unique<Child>();
    if (ec || !child->Launch(exe, world, data, error))
        return false;
    std::promise<unsigned short> ready;
    auto                         result = ready.get_future();
    try
    {
        child->reader = std::thread(&Child::Read, child.get(), std::move(ready));
    }
    catch (const std::system_error&)
    {
        return false;
    }
    if (result.wait_for(60s) != std::future_status::ready)
    {
        error = "The local world took too long to open.";
        return false;
    }
    port_ = result.get();
    if (!port_)
    {
        error = "Could not open the local world. Check Local/logs for details.";
        return false;
    }
    child_ = std::move(child);
    error.clear();
    return true;
}

void LocalServer::Stop()
{
    child_.reset();
    port_ = 0;
}
