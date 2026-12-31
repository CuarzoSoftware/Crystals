#ifndef CLIENT_H
#define CLIENT_H

#include <optional>
#include <vector>
#include <CZ/Core/CZWeak.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/LClient.h>
#include <string>

class Client final : public CZ::LClient
{
public:
    Client(const void *params) : LClient(params) {}
    ~Client();
    std::string dbusId;

    /// Notifies Heaven that this client is active, along with its credentials and the app id of
    /// its active @p toplevel (nullable: then @p appId, if any).
    // pid: the app's when not this client's (a dialog shown for it, see Crystals::updateActiveHeavenClient())
    void setActiveHeavenClient(CZ::LToplevelRole *toplevel, const std::string &appId = {}, std::optional<pid_t> pid = {}) noexcept;

    /// The app's process, or 0 if unknown or shared by several apps (X11 apps through
    /// xwayland-satellite all have the satellite's).
    pid_t appPid() noexcept;

    /// How long it may take to answer a ping before it's considered hung.
    static constexpr CZ::UInt32 PingTimeoutMs { 3000 };

    /**
     * @brief Whether it answers (xdg_wm_base's ping): false if it hasn't answered one for PingTimeoutMs.
     *
     * Each call sends the next ping, so ask now and then (e.g. every second): a hung client is only
     * known to be so some time after the first call.
     */
    bool checkResponding() noexcept;

    /// What the user let it capture until now (see CaptureManager).
    struct CapturePermission
    {
        bool screens { false }; ///< All of them, and the windows
        std::vector<CZ::CZWeak<CZ::LToplevelRole>> windows {};
        CZ::UInt32 denials { 0 };

        /// @param window `nullptr` for a screen.
        bool covers(const CZ::LToplevelRole *window) const noexcept
        {
            if (screens)
                return true;

            for (const auto &w : windows)
                if (w && w.get() == window)
                    return true;

            return false;
        }
    } capturePermission;

    void pong(CZ::UInt32 serial) override;

    /// Whether it can be the input method or a virtual keyboard: false for Flatpak and Snap apps, except Fcitx.
    bool mayTypeInOthers() noexcept;

private:
    std::optional<bool> m_mayTypeInOthers; // Once known
    bool m_pinged { false }; // Not answered yet
    CZ::UInt32 m_pingSerial { 0 }, m_pingMs { 0 };
};

#endif // CLIENT_H
