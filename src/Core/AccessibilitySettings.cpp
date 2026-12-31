#include <Core/AccessibilitySettings.h>
#include <Core/Log.h>
#include <Core/CZEventSource.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Seat/LOutput.h>
#include <Effects/Zoom.h>
#include <Effects/SurfaceBlurManager.h>
#include <sys/inotify.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>

namespace
{
struct Settings
{
    bool scrollZoom { false };
    AccessibilitySettings::Modifier zoomModifier { AccessibilitySettings::Modifier::Super };
    bool reduceTransparency { false };
    bool onlyNewDamage { false };
    bool debugShortcuts { true };
};

struct State
{
    Settings settings;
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

static Settings Load() noexcept
{
    Settings st;
    std::ifstream file { ConfigDir() / "accessibility.conf" };
    std::string line;

    while (std::getline(file, line))
    {
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        const std::string key { Trim(line.substr(0, eq)) }, value { Trim(line.substr(eq + 1)) };

        if (key == "ScrollZoom")
            st.scrollZoom = value == "true" || value == "1";
        else if (key == "ReduceTransparency")
            st.reduceTransparency = value == "true" || value == "1";
        else if (key == "OnlyNewDamage")
            st.onlyNewDamage = value == "true" || value == "1";
        else if (key == "DebugShortcuts")
            st.debugShortcuts = value == "true" || value == "1";
        else if (key == "ZoomModifier")
        {
            if (value == "Alt")
                st.zoomModifier = AccessibilitySettings::Modifier::Alt;
            else if (value == "Control")
                st.zoomModifier = AccessibilitySettings::Modifier::Control;
            else
                st.zoomModifier = AccessibilitySettings::Modifier::Super;
        }
    }

    return st;
}

void AccessibilitySettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = Load();
    SurfaceBlurManager::ApplyAvailability();

    // Changes: the file is renamed into place (see System Settings), watch the directory
    const auto dir { ConfigDir() };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const int fd { inotify_init1(IN_NONBLOCK | IN_CLOEXEC) };

    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0)
    {
        if (fd >= 0)
            close(fd);

        Log(CZWarning, CZLN, "Can't watch {}: accessibility settings apply on restart only", dir.string());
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

                if (ev->len > 0 && std::string(ev->name) == "accessibility.conf")
                    changed = true;

                p += sizeof(inotify_event) + ev->len;
            }

        if (!changed)
            return;

        const bool reduceTransparency { s->settings.reduceTransparency };
        const bool onlyNewDamage { s->settings.onlyNewDamage };
        s->settings = Load();

        if (onlyNewDamage != s->settings.onlyNewDamage)
            for (LOutput *output : compositor()->outputs())
                output->repaint();

        if (reduceTransparency != s->settings.reduceTransparency)
            SurfaceBlurManager::ApplyAvailability();

        // Turned off: the zoomed screens go back to normal
        if (!s->settings.scrollZoom)
            Zoom::ResetAll();
    });
}

void AccessibilitySettings::Clear() noexcept
{
    s.reset();
}

bool AccessibilitySettings::ReduceTransparency() noexcept
{
    return s && s->settings.reduceTransparency;
}

bool AccessibilitySettings::OnlyNewDamage() noexcept
{
    return s && s->settings.onlyNewDamage;
}

bool AccessibilitySettings::DebugShortcuts() noexcept
{
    return !s || s->settings.debugShortcuts;
}

bool AccessibilitySettings::ScrollZoom() noexcept
{
    return s && s->settings.scrollZoom;
}

AccessibilitySettings::Modifier AccessibilitySettings::ZoomModifier() noexcept
{
    return s ? s->settings.zoomModifier : Modifier::Super;
}
