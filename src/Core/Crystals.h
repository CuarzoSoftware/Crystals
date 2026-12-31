#ifndef COMPOSITOR_H
#define COMPOSITOR_H

#include <Core/Types.h>
#include <Louvre/Louvre.h>
#include <Louvre/LCompositor.h>
#include <AK/AKApp.h>
#include <AssetBroker/ABCore.h>
#include <Heaven/Compositor/HNCompositor.h>
#include <CZ/Core/CZColorSchemeMonitor.h>

using namespace CZ;
using namespace CZ::HNCompositorAPI;

class Crystals final : public LCompositor
{
public:
    Crystals() noexcept;
    const std::vector<Client*> &clients() const noexcept { return (std::vector<Client*> &)LCompositor::clients(); };
    std::shared_ptr<AKApp> app;
    std::shared_ptr<Scene> scene;
    std::shared_ptr<HNCompositor> heaven;
    std::shared_ptr<ABCore> assetBroker; ///< Always ABMode::Local (see initialized())

    /// The layer surface scope of Desk (the desktop: background and icons).
    static constexpr const char *DeskScope { "cz-desk" };

    /// Whether @p surface is (part of) the desktop.
    static bool IsDesk(LSurface *surface) noexcept;

    /// Layer surface scopes of the shell's panels: above every other surface (see Scene).
    static constexpr const char *ShellScopes[] { "cz-shelf-dock", "cz-shelf-drop", "cz-firmament-topbar" };

    /// Whether @p surface is (part of) a shell panel (a dock, the top bar).
    static bool IsShell(LSurface *surface) noexcept;

    /// Layer surface scope of Launchpad: above the top bars, below the docks (see Scene).
    static constexpr const char *LaunchpadScope { "cz-launchpad" };

    /// Whether @p client is part of the desktop shell: the top bar, the dock, Launchpad or Desk.
    static bool IsShellClient(const LClient *client) noexcept;

    /// Whether @p client is the top bar (Firmament).
    static bool IsTopbarClient(const LClient *client) noexcept;

    /// Whether @p surface is (part of) Launchpad.
    static bool IsLaunchpad(LSurface *surface) noexcept;

    /// Layer surface scopes of Gazette (notification banners and center): above the shell and Exposé.
    static constexpr const char *NotificationsScopePrefix { "cz-gazette" };

    /// Whether @p surface is (part of) Gazette's banners or notification center.
    static bool IsNotifications(LSurface *surface) noexcept;

    /// Whether Gazette's notification center is shown on @p output.
    static bool NotificationCenterShownOn(const LOutput *output) noexcept;

    /**
     * @brief Keeps Louvre's stacking (used for input) like the scene's: the shell panels at the top
     *        of the overlay layer, the desktop at the bottom of the background layer.
     */
    void restack() noexcept;

    /// The client of the desktop (Desk), if running.
    Client *deskClient() const noexcept;

    /**
     * @brief Tells Heaven which client's menus to show: the active toplevel's, or the desktop's when
     *        no toplevel is active (like Finder on macOS), or none.
     */
    void updateActiveHeavenClient() noexcept;

    /**
     * @brief Lets apps tell where their DBusMenu menus are (org_kde_kwin_appmenu, e.g. GTK ones with
     *        appmenu-gtk-module) only if the bar can show them.
     */
    void updateAppMenuGlobal() noexcept;

    /**
     * @brief The desktop was clicked: it becomes the active "app" (its menus show right away) and
     *        the active toplevel is deactivated, until a toplevel is activated again.
     */
    void activateDesk() noexcept;

    /// Whether the desktop is the active "app" (see activateDesk()).
    bool deskActive() const noexcept { return m_deskActive; }

    /**
     * @brief The active window closed and @p toplevel was picked to take over (see
     *        Workspaces::activateCurrent()): if no window is active meanwhile, its menus are
     *        announced right away, not once it acks the activation (the bar would show the desktop's
     *        menus in between). nullptr forgets it (see Seat::activeToplevelChanged()).
     */
    void setActivating(CZ::LToplevelRole *toplevel) noexcept;

    /// A toplevel was activated: the desktop (or an app without windows) is no longer the active "app".
    void deactivateDesk() noexcept { m_deskActive = false; m_windowlessApp = nullptr; }

    /**
     * @brief The app's client @p toplevel belongs to: its own, or the app's it was shown for.
     *
     * A window may be another app's dialog, e.g. Desk's file chooser (the portal's) for an app: it
     * has that app's id (see MToplevel::setAppId()). If a connection owns that id on the session bus
     * (Marco and GTK apps own theirs, see ShellBus::NameOwner()) and it's a client with menus
     * (registered with Heaven), it's that client.
     *
     * The bar still shows the toplevel's own client's menus (its process names them after the app,
     * see updateActiveHeavenClient()).
     */
    Client *appClient(CZ::LToplevelRole *toplevel) const noexcept;

    /**
     * @brief A connection owns @p appId on the session bus (see ShellBus).
     *
     * If the user just launched that app (see Attention::UserLaunched()) and it has no window yet
     * (e.g. it asks for a file first), it becomes the active app, like on macOS: its menus show
     * (once it registered with Heaven) and the active window is deactivated, until a window is
     * activated or the desktop clicked.
     */
    void appIdOwned(const std::string &appId) noexcept;

    /// The client is being destroyed (see Client).
    void clientDestroyed(Client *client) noexcept;

    /**
     * @brief The desktop's light/dark preference (what Firmament's Dark Mode sets).
     *
     * Followed through CZColorSchemeMonitor (the XDG settings portal): Kay nodes (e.g. window buttons)
     * get it through the scene, decorations are refreshed.
     */
    CZColorScheme colorScheme() const noexcept { return m_colorScheme; }
    void setColorScheme(CZColorScheme scheme) noexcept;

private:
    void initColorScheme() noexcept;
    CZColorScheme m_colorScheme { CZColorScheme::Light };
    std::shared_ptr<CZColorSchemeMonitor> m_colorSchemeMonitor;
    bool m_deskActive { false };
    CZWeak<CZ::LToplevelRole> m_activating; // See setActivating()
    Client *m_windowlessApp { nullptr }; // See appIdOwned()
    std::string m_windowlessAppId;
    bool m_restacking { false };
    void initialized() noexcept override;
    void uninitialized() noexcept override;
    LFactoryObject *createObjectRequest(LFactoryObject::Type objectType, const void *params) override;
    bool globalsFilter(LClient *client, LGlobal *global) override;
};

#endif // COMPOSITOR_H
