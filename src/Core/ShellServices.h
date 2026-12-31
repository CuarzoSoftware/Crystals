#ifndef SHELLSERVICES_H
#define SHELLSERVICES_H

#include <filesystem>

/**
 * @brief Starts the desktop shell: the top bar, the dock, the desktop, notifications, text input
 *        (emojis and input methods) and Launchpad.
 *
 * In a Cuarzo session (started by cuarzo-session, which sets CUARZO_SESSION_SERVICES) each one is a
 * systemd user service (cz-firmament.service, cz-shelf.service...): they're started again if they
 * crash, and stopped with the session (cuarzo-session.target).
 *
 * Services don't inherit Crystals' environment: it's written to `$XDG_RUNTIME_DIR/cuarzo-session.env`,
 * which they read. The apps launched from them get it as well (e.g. the login's PATH).
 *
 * Those without a service (or without systemd, or Crystals started by itself) are launched directly.
 */
class ShellServices
{
public:
    /// Reads CUARZO_SESSION_SERVICES and unsets it: a nested Crystals isn't the session's. Before
    /// anything is launched.
    static void Init() noexcept;

    /// Starts them all, once clients can connect.
    static void Start() noexcept;

    /// Shows Launchpad when it isn't running (e.g. it crashed too many times).
    static void StartLaunchpad() noexcept;

    /// Removes the environment's file: from here on they can't be started again.
    static void Clear() noexcept;

private:
    static std::filesystem::path EnvironmentFile() noexcept;
    static bool WriteEnvironment() noexcept;
};

#endif // SHELLSERVICES_H
