#include <Core/ShellServices.h>
#include <Core/Log.h>
#include <CZ/Louvre/LLauncher.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

using namespace CZ;

extern char **environ;

static bool s_services { false };

void ShellServices::Init() noexcept
{
    const char *value { getenv("CUARZO_SESSION_SERVICES") };
    s_services = value && strcmp(value, "1") == 0;
    unsetenv("CUARZO_SESSION_SERVICES");
}

std::filesystem::path ShellServices::EnvironmentFile() noexcept
{
    const char *runtime { getenv("XDG_RUNTIME_DIR") };
    return runtime && *runtime ? std::filesystem::path(runtime) / "cuarzo-session.env" : std::filesystem::path();
}

// Set by systemd or the shell for this very process
static bool OwnVariable(std::string_view name) noexcept
{
    static constexpr std::string_view names[] {
        "_", "SHLVL", "PWD", "OLDPWD", "INVOCATION_ID", "JOURNAL_STREAM", "NOTIFY_SOCKET", "MANAGERPID",
        "SYSTEMD_EXEC_PID", "LISTEN_PID", "LISTEN_FDS", "LISTEN_FDNAMES", "WATCHDOG_PID", "WATCHDOG_USEC",
        "WAYLAND_DISPLAY", "CZ_REAM_LOG_LEVEL" }; // The last two are set below, as LLauncher does
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

// As systemd reads it (see EnvironmentFile= in systemd.exec(5))
static void Append(std::string &out, std::string_view name, std::string_view value) noexcept
{
    out += name;
    out += "=\"";

    for (const char c : value)
    {
        if (c == '"' || c == '\\' || c == '$' || c == '`')
            out += '\\';

        out += c;
    }

    out += "\"\n";
}

bool ShellServices::WriteEnvironment() noexcept
{
    const auto path { EnvironmentFile() };

    if (path.empty())
        return false;

    std::string content;

    for (char **e { environ }; *e; e++)
    {
        const std::string_view var { *e };
        const size_t eq { var.find('=') };

        if (eq == std::string_view::npos || eq == 0)
            continue;

        const std::string_view name { var.substr(0, eq) };

        // E.g. exported bash functions (BASH_FUNC_x%%) aren't valid names for systemd
        if (OwnVariable(name) || std::isdigit((unsigned char)name[0]) ||
            !std::all_of(name.begin(), name.end(), [](unsigned char c){ return std::isalnum(c) || c == '_'; }))
            continue;

        Append(content, name, var.substr(eq + 1));
    }

    if (const char *display { getenv("CZ_LOUVRE_WAYLAND_DISPLAY") })
        Append(content, "WAYLAND_DISPLAY", display);

    Append(content, "CZ_REAM_LOG_LEVEL", "2");

    // Only for the user: it may hold tokens
    unlink(path.c_str());
    const int fd { open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR) };

    if (fd < 0)
        return false;

    size_t written { 0 };

    while (written < content.size())
    {
        const ssize_t n { write(fd, content.data() + written, content.size() - written) };

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0)
            break;

        written += size_t(n);
    }

    close(fd);

    if (written == content.size())
        return true;

    unlink(path.c_str());
    return false;
}

void ShellServices::Start() noexcept
{
    if (s_services && !WriteEnvironment())
    {
        Log(CZWarning, CZLN, "Can't write the session's environment: the shell is launched without its services");
        s_services = false;
    }

    static constexpr struct { const char *name, *command; } apps[] {
        { "cz-firmament", "cz-firmament" },
        { "cz-shelf", "cz-shelf" },
        { "cz-desk", "cz-desk" },
        { "cz-gazette", "cz-gazette" }, // Notifications (optional, see the Cuarzo Framework's with_gazette)
        { "cz-text-input", "cz-text-input" }, // The emoji picker, and runs the input method (optional, with_text_input)
        { "cz-launchpad", "cz-launchpad --background" }, // Hidden until F4, the four finger pinch or its dock tile (optional, with_launchpad)
    };

    for (const auto &app : apps)
    {
        std::string command { app.command };

        // Without its service (e.g. an older version): launched directly. Failures of a previous session
        // are forgotten: systemd would refuse to start it
        if (s_services)
        {
            const std::string service { std::string(app.name) + ".service" };
            command = "systemctl --user reset-failed " + service + " 2>/dev/null; "
                      "systemctl --user --quiet --no-block restart " + service + " 2>/dev/null || " + command;
        }

        LLauncher::launch(command);
    }
}

void ShellServices::StartLaunchpad() noexcept
{
    // The service is up once it has its bus name, then cz-launchpad shows that one (or is it, if it
    // couldn't be started)
    if (s_services)
        LLauncher::launch("systemctl --user reset-failed cz-launchpad.service 2>/dev/null; "
                          "systemctl --user --quiet start cz-launchpad.service 2>/dev/null; cz-launchpad");
    else
        LLauncher::launch("cz-launchpad");
}

void ShellServices::Clear() noexcept
{
    if (s_services)
        unlink(EnvironmentFile().c_str());
}
