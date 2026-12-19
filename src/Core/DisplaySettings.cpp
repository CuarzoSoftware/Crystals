#include <Core/DisplaySettings.h>
#include <Core/OutputConfig.h>
#include <Core/Log.h>
#include <CZ/Core/CZEventSource.h>
#include <Seat/Seat.h>
#include <CZ/Louvre/Seat/LOutput.h>
#include <sys/inotify.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <unordered_map>
#include <unistd.h>

namespace
{
struct State
{
    std::unordered_map<std::string, bool> oversampling; // By display, only those changed
    std::shared_ptr<CZEventSource> watch;
};

std::unique_ptr<State> s;
}

static std::string Trim(const std::string &str) noexcept
{
    const auto b { str.find_first_not_of(" \t\r\n") };

    if (b == std::string::npos)
        return {};

    return str.substr(b, str.find_last_not_of(" \t\r\n") - b + 1);
}

static std::filesystem::path ConfigDir() noexcept
{
    if (const char *config { getenv("XDG_CONFIG_HOME") }; config && config[0] == '/')
        return std::filesystem::path(config) / "cz-crystals";

    if (const char *home { getenv("HOME") })
        return std::filesystem::path(home) / ".config" / "cz-crystals";

    return {};
}

static void Load() noexcept
{
    s->oversampling.clear();
    std::ifstream file { ConfigDir() / "displays.conf" };
    std::string line, group;

    while (std::getline(file, line))
    {
        line = Trim(line);

        if (line.empty() || line[0] == '#')
            continue;

        if (line[0] == '[')
        {
            group = Trim(line.substr(1, line.find(']') - 1));
            continue;
        }

        const auto eq { line.rfind('=') }; // Display names may hold '=' (made '_' by OutputConfig, but just in case)

        if (eq == std::string::npos || group != "Oversampling")
            continue;

        const std::string value { Trim(line.substr(eq + 1)) };
        s->oversampling[Trim(line.substr(0, eq))] = !(value == "false" || value == "0");
    }
}

void DisplaySettings::Apply(LOutput *output) noexcept
{
    if (!s || !output)
        return;

    const auto it { s->oversampling.find(OutputConfig::DisplayId(output)) };
    const bool enabled { it == s->oversampling.end() || it->second };

    if (output->oversamplingEnabled() != enabled)
    {
        Log(CZInfo, CZLN, "Oversampling {} on {}", enabled ? "enabled" : "disabled", output->name());
        output->enableOversampling(enabled); // Repaints it if it uses a fractional scale
    }
}

static void ApplyAll() noexcept
{
    for (LOutput *o : seat()->outputs())
        DisplaySettings::Apply(o);
}

void DisplaySettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    Load();
    ApplyAll();

    // Changes: the file is renamed into place (see System Settings), watch the directory
    const auto dir { ConfigDir() };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const int fd { inotify_init1(IN_NONBLOCK | IN_CLOEXEC) };

    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0)
    {
        if (fd >= 0)
            close(fd);

        Log(CZWarning, CZLN, "Can't watch {}: display settings apply on restart only", dir.string());
        return;
    }

    s->watch = CZEventSource::Make(fd, EPOLLIN, CZOwn::Own, [](int fd, UInt32, CZEventSource *) {
        alignas(inotify_event) char buf[4096];
        ssize_t n;
        bool changed { false };

        while ((n = read(fd, buf, sizeof(buf))) > 0)
            for (char *p = buf; p < buf + n;)
            {
                auto *ev { reinterpret_cast<inotify_event*>(p) };

                if (ev->len > 0 && std::string(ev->name) == "displays.conf")
                    changed = true;

                p += sizeof(inotify_event) + ev->len;
            }

        if (!changed)
            return;

        Load();
        ApplyAll();
    });
}

void DisplaySettings::Clear() noexcept
{
    s.reset();
}
