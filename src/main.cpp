#include <Core/Crystals.h>
#include <CZ/Louvre/LLauncher.h>
#include <Core/GraphicsSettings.h>
#include <Core/ShellServices.h>
#include <CZ/Core/Utils/CZThread.h>

int main(void)
{
    // Displays > Graphics in System Settings (GPU, buffering, direct scanout, DRM API): before
    // anything reads the environment variables they set
    GraphicsSettings::Apply();

    /*
    setenv("XKB_DEFAULT_LAYOUT",         "latam", 1);
    setenv("CZ_REAM_GAPI",               "GL", 1);
    */

    // Qt apps use the Cuarzo platform theme plugin, even if the session set another one.
    setenv("QT_QPA_PLATFORMTHEME",       "cuarzo", 1);
    // A Wayland session, even when started from a tty (XDG_SESSION_TYPE=tty): Qt only picks its
    // Wayland backend by itself when this says so, else it may fall back to X11, where the Cuarzo
    // theme plugin can't identify its windows (no global menus).
    setenv("XDG_SESSION_TYPE",           "wayland", 1);
    setenv("QT_QPA_PLATFORM",            "wayland;xcb", 0);

    // The desktop name portals use to pick their backends (see xdg-desktop-portal-cz).
    setenv("XDG_CURRENT_DESKTOP",        "Cuarzo", 1);

    setenv("CZ_LOUVRE_WAYLAND_DISPLAY",  "louvre", 0);
    setenv("CZ_LOUVRE_ENABLE_LIBSEAT",   "1", 0);
    setenv("CZ_SRM_BUFFERING",           "3", 0); // Triple buffering by default (render the next frame while a page flip is pending), see GraphicsSettings

    // Logs: errors only by default (see CZLogger), more with each project's *_LOG_LEVEL (0-6), e.g.
    // CZ_CRYSTALS_LOG_LEVEL=4 for info. Launched apps inherit them.

    ShellServices::Init();
    LLauncher::startDaemon();

    Crystals compositor;

    if (!compositor.start())
        return 1;

    // The screens' threads ask for it too (see SRMRenderer). Apps don't get it: LLauncher's daemon
    // was started before
    CZ::CZThread::RequestHighPriority();

    // Apps started through D-Bus / systemd activation get the theme too (they don't inherit our
    // environment). Note: this updates the user's whole systemd session.
    // The portal backends (e.g. screen casting, xdg-desktop-portal-cz) need the display and the desktop
    // name too.
    LLauncher::launch("dbus-update-activation-environment --systemd QT_QPA_PLATFORMTHEME WAYLAND_DISPLAY XDG_CURRENT_DESKTOP");

    // The top bar, the dock, the desktop, notifications and Launchpad
    ShellServices::Start();

    while (compositor.state() != LCompositor::Uninitialized)
        compositor.dispatch(-1);

    ShellServices::Clear();
    return 0;
}

