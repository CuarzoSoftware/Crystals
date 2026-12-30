#ifndef SHELLBUS_H
#define SHELLBUS_H

#include <Core/Types.h>
#include <string>
#include <vector>

struct sd_bus;

/**
 * @brief Crystals ↔ Shelf (the dock) and Desk, through the session bus.
 *
 * Crystals owns org.cuarzo.Crystals, with a method on /org/cuarzo/Crystals (interface
 * org.cuarzo.Crystals), only for Desk (the caller's process must be Desk's):
 * - OpenFromIcon(s title, i x, i y, i width, i height): Desk is about to map a window with that title,
 *   opened from the desktop icon at that rect (global coordinates). It grows from there (see
 *   OpenFromIcon). Desk waits for the reply before mapping it.
 *
 * And these for any process of the session's user:
 * - AppProcess(s app id) → u pid: the process of a window with that (xdg_toplevel) app id, 0 if
 *   there's none or it's unknown (X11 apps, all behind xwayland-satellite). Shelf makes a desktop
 *   entry from its command line for apps without one (see Shelf's pinning).
 * - Apps() → a(sub): the apps with windows, for Firmament's Force Quit window: the app id, process and
 *   whether it responds (see Client::checkResponding(), known by asking every second or so) of each
 *   one. An app may be there several times: once per process and app id of its windows. Desk is
 *   always there, the rest of the shell and those whose process is unknown (X11 apps) never.
 * - PlayInterfaceSound(s name): plays the sound theme sound @p name (letters, digits and dashes,
 *   e.g. "mail-sent", Cuarzo's theme first, see SoundSettings::SoundPath()) through the alert
 *   output, if the user didn't turn interface sounds off. Each name at most a few times a second.
 * - RestoreTabGroup(u id, i window): brings back a minimized group of tabs, with that window of the
 *   ones announced shown (-1: the one it showed).
 * - CloseTabGroup(u id): closes every window of a minimized group of tabs.
 *
 * Crystals emits, on /org/cuarzo/Crystals (interface org.cuarzo.Crystals):
 * - AppAttention(s app id): the app's dock icon bounces (see Attention). The dock isn't shown for it.
 * - FullscreenChanged(b fullscreen, s output name): whether that output shows a fullscreen window's
 *   workspace (its dock auto-hides there, even if auto-hide is disabled).
 * - WorkspaceChanged(s output name, u index): that output switched to another workspace (e.g.
 *   Gazette hides its notification center).
 * - TabGroupMinimized(u id, a(ss) windows, u shown): a group of tabs (see Tabs) was minimized, or
 *   changed while it is: the app id and title of each window in the order of its tabs, and which
 *   one it shows. Its windows aren't minimized themselves. Without windows: it was brought back, or
 *   it's gone.
 *
 * Shelf emits, on /org/cuarzo/Shelf (interface org.cuarzo.Shelf):
 * - AppLaunched(s app id): the user launched it from the dock: its first window is shown wherever
 *   it opens (see Attention::UserLaunched()).
 * - Started(): Shelf (re)started: the current FullscreenChanged state is sent again, and the
 *   TabGroupMinimized of each minimized group.
 * - TabGroupRect(u id, i x, i y, i width, i height): where it shows that group, in the surface it
 *   gives the spots of windows on (wlr-foreign-toplevel-management's set_rectangle). The group flies
 *   there (see MinimizeAnimation).
 *
 * Desk emits, on /org/cuarzo/Desk (interface org.cuarzo.Desk):
 * - AppLaunched(s app id): the user opened an app (or a file with it) from the desktop or a folder
 *   window: like Shelf's (only Desk's own are taken).
 *
 * Launchpad (cz-launchpad) emits, on /org/cuarzo/Launchpad (interface org.cuarzo.Launchpad):
 * - AppLaunched(s app id): the user opened an app from it: like Shelf's.
 *
 * And it's shown and hidden through its Toggle, Show and Hide methods (see Launchpad()): F4 and
 * the four finger pinch (see Keyboard and Pointer).
 *
 * Firmament (the top bar) has a ShowForceQuit() method on /org/cuarzo/Firmament (interface
 * org.cuarzo.Firmament): ⌥⌘Esc (see ShowForceQuit() and Keyboard).
 */
class ShellBus
{
public:
    /// Connects and listens to Shelf (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    /// The session bus connection (nullptr if not connected), e.g. for CaptureBus.
    static sd_bus *Bus() noexcept;

    /**
     * @brief The connection (unique name, e.g. ":1.42") owning the well-known @p name, empty if none.
     *
     * Known from the names taken since Crystals started (NameOwnerChanged). Marco and GTK apps own
     * their app id (see Crystals::appClient()).
     */
    static const std::string &NameOwner(const std::string &name) noexcept;

    /// The well-known names @p uniqueName owns (see NameOwner()).
    static std::vector<std::string> NamesOwnedBy(const std::string &uniqueName) noexcept;

    static void EmitAppAttention(const std::string &appId) noexcept;
    static void EmitFullscreenChanged(bool fullscreen, const std::string &output) noexcept;
    static void EmitWorkspaceChanged(const std::string &output, UInt32 index) noexcept;

    /// A window of a group of tabs, for the dock.
    struct TabWindow { std::string appId, title; };

    /// See TabGroupMinimized above.
    static void EmitTabGroupMinimized(UInt32 id, const std::vector<TabWindow> &windows, UInt32 shown) noexcept;

    enum class LaunchpadAction { Toggle, Show, Hide };

    /// Shows or hides Launchpad, on the screen the cursor is on. Started if it isn't running
    /// (unless it's to hide it).
    static void Launchpad(LaunchpadAction action) noexcept;

    /// Hides Launchpad if it's shown: an app was opened from elsewhere (the dock, Desk), or a
    /// window showed up or was activated.
    static void HideLaunchpad() noexcept;

    /// Shows Firmament's Force Quit window.
    static void ShowForceQuit() noexcept;
};

#endif // SHELLBUS_H
