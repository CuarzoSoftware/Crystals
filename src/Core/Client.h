#ifndef CLIENT_H
#define CLIENT_H

#include <optional>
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
};

#endif // CLIENT_H
