#include <fstream>
#include <Core/Client.h>
#include <Core/Crystals.h>
#include <Core/Types.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Roles/LSurface.h>
#include <CZ/Core/CZTime.h>
#include <cctype>
#include <filesystem>
#include <system_error>

// True if the client process is xwayland-satellite, which bridges every X11 app through a single
// Wayland client (so its pid/process name don't identify the actual app).
static bool IsXWaylandSatellite(pid_t pid) noexcept
{
    if (pid <= 0)
        return false;

    std::error_code ec;
    const auto exe { std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec) };
    return !ec && exe.filename() == "xwayland-satellite";
}

// Display name derived from an X11 WM_CLASS-based app id: last reverse-DNS component, capitalized
// (e.g. "firefox" -> "Firefox", "org.inkscape.Inkscape" -> "Inkscape").
static std::string NameFromAppId(const std::string &appId) noexcept
{
    std::string name { appId.substr(appId.find_last_of('.') == std::string::npos ? 0 : appId.find_last_of('.') + 1) };

    if (name.empty())
        name = appId;

    if (!name.empty())
        name[0] = std::toupper(static_cast<unsigned char>(name[0]));

    return name;
}

pid_t Client::appPid() noexcept
{
    pid_t pid { 0 };
    credentials(&pid);
    return IsXWaylandSatellite(pid) ? 0 : pid;
}

bool Client::checkResponding() noexcept
{
    if (m_pinged)
        return CZTime::Ms() - m_pingMs < PingTimeoutMs;

    m_pingSerial = CZTime::NextSerial();
    m_pingMs = CZTime::Ms();
    m_pinged = ping(m_pingSerial); // false: it has no windows, it can't be asked
    return true;
}

void Client::pong(UInt32 serial)
{
    if (serial == m_pingSerial)
        m_pinged = false;
}

Client::~Client()
{
    GetCompositor()->clientDestroyed(this);
}

void Client::setActiveHeavenClient(LToplevelRole *toplevel, const std::string &appIdIfNone, std::optional<pid_t> appPid) noexcept
{
    auto heaven { GetCompositor()->heaven };

    if (!heaven)
        return;

    pid_t pid {};
    uid_t uid {};
    gid_t gid {};
    credentials(&pid, &uid, &gid);

    const std::string appId { toplevel ? toplevel->appId() : appIdIfNone };
    std::string appName;

    if (IsXWaylandSatellite(pid))
    {
        // The satellite maps the X11 WM_CLASS to the xdg_toplevel app id, which is the best name we
        // have (the bar may still resolve the app id to a .desktop entry for its actions). Its pid is the satellite's own, shared by every X11 app, so don't advertise it (the
        // bar would otherwise e.g. SIGTERM the satellite on "Quit", killing all X11 apps).
        appName = NameFromAppId(appId);
        pid = 0;
    }

    if (appPid)
        pid = *appPid;

    // Its DBusMenu menus, for apps that aren't Heaven clients. Dialogs without them show their window's.
    HNDBusMenuAddress dbusMenu;

    for (LSurface *surface = toplevel ? toplevel->surface() : nullptr; surface && dbusMenu.empty(); surface = surface->parent())
        dbusMenu = { surface->appMenu().serviceName, surface->appMenu().objectPath };

    heaven->setActiveClient(dbusId, pid, uid, gid, appId, appName, dbusMenu);
}

bool Client::mayTypeInOthers() noexcept
{
    if (m_mayTypeInOthers)
        return *m_mayTypeInOthers;

    pid_t pid { 0 };
    credentials(&pid);
    const std::string proc { "/proc/" + std::to_string(pid) };
    bool allowed { true };

    if (std::ifstream info { proc + "/root/.flatpak-info" }; info)
    {
        allowed = false;

        for (std::string line; std::getline(info, line);)
            if (line == "name=org.fcitx.Fcitx5")
                allowed = true;
    }
    else if (std::ifstream cgroup { proc + "/cgroup" }; cgroup)
    {
        for (std::string line; std::getline(cgroup, line);)
            if (line.find("/snap.") != std::string::npos)
                allowed = false;
    }

    m_mayTypeInOthers = allowed;
    return allowed;
}
