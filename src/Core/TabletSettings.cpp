#include <Core/TabletSettings.h>
#include <Core/Log.h>
#include <Core/CZEventSource.h>
#include <linux/input-event-codes.h>
#include <sys/inotify.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <unistd.h>

namespace
{
using Action = TabletSettings::Action;

struct Settings
{
    std::string display;
    bool keepProportions { false };
    Float32 tipFeel { 0.f };
    Action lower { Action::RightClick, {} };
    Action upper { Action::MiddleClick, {} };
    std::map<UInt32, Action> pad; // By index
};

struct State
{
    Settings settings;
    std::shared_ptr<CZEventSource> watch;
};

std::unique_ptr<State> s;

const Settings &Current() noexcept
{
    static const Settings defaults;
    return s ? s->settings : defaults;
}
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

// What isn't known is left as it is
static void ParseAction(const std::string &value, Action &action) noexcept
{
    static constexpr std::pair<const char*, Action::Type> names[]
    {
        { "App", Action::App },
        { "RightClick", Action::RightClick },
        { "MiddleClick", Action::MiddleClick },
        { "Expose", Action::Expose },
        { "ShowDesktop", Action::ShowDesktop },
        { "Launchpad", Action::Launchpad },
        { "Keys", Action::Keys },
        { "None", Action::None }
    };

    std::istringstream words { value };
    std::string name;
    words >> name;

    for (const auto &[text, type] : names)
    {
        if (name != text)
            continue;

        action = { type, {} };

        if (type == Action::Keys)
            for (UInt32 code; words >> code;)
                if (code > 0 && code < BTN_MISC && action.keys.size() < 8) // Keyboards don't have more
                    action.keys.emplace_back(code);
    }
}

static Settings Load() noexcept
{
    static constexpr std::string_view PadPrefix { "PadButton" };
    Settings st;
    std::ifstream file { ConfigDir() / "tablet.conf" };
    std::string line;

    while (std::getline(file, line))
    {
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        const std::string key { Trim(line.substr(0, eq)) }, value { Trim(line.substr(eq + 1)) };

        if (key == "Display")
            st.display = value;
        else if (key == "KeepProportions")
            st.keepProportions = value == "true" || value == "1";
        else if (key == "TipFeel")
            st.tipFeel = std::clamp(Float32(std::atof(value.c_str())), -1.f, 1.f);
        else if (key == "LowerButton")
            ParseAction(value, st.lower);
        else if (key == "UpperButton")
            ParseAction(value, st.upper);
        else if (key.starts_with(PadPrefix))
        {
            const int number { std::atoi(key.c_str() + PadPrefix.size()) };

            if (number > 0)
                ParseAction(value, st.pad[UInt32(number - 1)]);
        }
    }

    // Clicks are the pens': they're where the pen is
    for (auto &[index, action] : st.pad)
        if (action.type == Action::RightClick || action.type == Action::MiddleClick)
            action = {};

    return st;
}

const std::string &TabletSettings::Display() noexcept { return Current().display; }
bool TabletSettings::KeepProportions() noexcept { return Current().keepProportions; }

Float32 TabletSettings::Pressure(Float32 measured) noexcept
{
    const Float32 feel { Current().tipFeel };

    // Soft: light presses count more. Firm: less
    return feel == 0.f || measured <= 0.f || measured >= 1.f ? measured : std::pow(measured, std::exp2(feel * 1.5f));
}

const TabletSettings::Action &TabletSettings::PenButton(UInt32 code) noexcept
{
    return code == BTN_STYLUS2 ? Current().upper : Current().lower;
}

const TabletSettings::Action &TabletSettings::PadButton(UInt32 index) noexcept
{
    static const Action app;
    const auto it { Current().pad.find(index) };
    return it == Current().pad.end() ? app : it->second;
}

void TabletSettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = Load();

    // Changes: the file is renamed into place (see System Settings), watch the directory
    const auto dir { ConfigDir() };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const int fd { inotify_init1(IN_NONBLOCK | IN_CLOEXEC) };

    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0)
    {
        if (fd >= 0)
            close(fd);

        Log(CZWarning, CZLN, "Can't watch {}: tablet settings apply on restart only", dir.string());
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

                if (ev->len > 0 && std::string(ev->name) == "tablet.conf")
                    changed = true;

                p += sizeof(inotify_event) + ev->len;
            }

        if (!changed)
            return;

        s->settings = Load();
    });
}

void TabletSettings::Clear() noexcept
{
    s.reset();
}
