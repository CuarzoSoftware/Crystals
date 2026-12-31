#ifndef SLEEPLOCK_H
#define SLEEPLOCK_H

#include <Core/Types.h>
#include <optional>

/**
 * @brief Locks the session when the computer sleeps (like macOS's "Require password after the
 *        screen saver begins or display is turned off").
 *
 * Read from `$XDG_CONFIG_HOME/cz-crystals/lockscreen.conf` (`~/.config/cz-crystals/lockscreen.conf`
 * by default), written by System Settings (Lock Screen, see its LockScreenSettings; both use
 * CZConfigLockScreen), when it's needed (every time the computer goes to sleep and wakes up):
 *
 * - RequirePasswordAfter (`[Sleep]`): seconds asleep after which waking it asks for the password,
 *   `0` (the default) for right away, or `never`.
 *
 * Right away: logind's PrepareForSleep is held back with a delay inhibitor (logind waits for it, at
 * most its InhibitDelayMaxSec) while the desktop is hidden: the screens show black and nothing gets
 * input, as while locked (see HidingDesktop()), until every output drew a frame that way (at most
 * HideTimeoutMs). The lock screen (cz-doorman-lock, launched like the shell's clients) is launched
 * once the computer wakes up, and the desktop stays hidden until it locks the session. So what was
 * on the screens is never seen. If it doesn't lock in RevealTimeoutMs (not installed, it failed...),
 * the desktop comes back.
 *
 * With a delay: once the computer wakes up, if it slept that long, the desktop is hidden and the
 * lock screen launched the same way (CLOCK_BOOTTIME counts the time asleep).
 *
 * Already locked: nothing to do.
 */
class SleepLock
{
public:
    /// Longest the computer is kept from sleeping while the desktop is hidden.
    static constexpr UInt32 HideTimeoutMs { 3000 };

    /// Longest the desktop stays hidden after waking up, waiting for the lock screen.
    static constexpr UInt32 RevealTimeoutMs { 10000 };

    /// The lock screen launched.
    static constexpr const char *LockCommand { "cz-doorman-lock" };

    /// After the event loop and Louvre's launcher started: connects to logind.
    static void Init() noexcept;
    static void Clear() noexcept;

    /// How long asleep before the password is required (seconds, 0: right away), or none: never.
    static std::optional<UInt32> RequirePasswordAfter() noexcept;

    /**
     * @brief Whether the desktop is hidden waiting for the lock screen: from going to sleep (or waking
     *        up) until the session locks.
     *
     * Counted as locked (see SessionLockManager::IsLocked()): only lock surfaces are shown and get
     * input, and there are none yet.
     */
    static bool HidingDesktop() noexcept;

    /// The session lock's state changed (see SessionLockManager::stateChanged()).
    static void LockStateChanged() noexcept;

    /// @p output finished a frame (see Output::paintGL()). Render thread, with the compositor's lock.
    static void OutputPainted(LOutput *output) noexcept;
};

#endif // SLEEPLOCK_H
