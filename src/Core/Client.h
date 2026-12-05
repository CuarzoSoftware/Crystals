#ifndef CLIENT_H
#define CLIENT_H

#include <Louvre/LClient.h>
#include <string>

class Client final : public CZ::LClient
{
public:
    Client(const void *params) : LClient(params) {}
    std::string dbusId;

    /// Notifies Heaven that this client is active, along with its credentials and the app id of
    /// its active @p toplevel (nullable).
    void setActiveHeavenClient(CZ::LToplevelRole *toplevel) noexcept;

    /// The app's process, or 0 if unknown or shared by several apps (X11 apps through
    /// xwayland-satellite all have the satellite's).
    pid_t appPid() noexcept;
};

#endif // CLIENT_H
