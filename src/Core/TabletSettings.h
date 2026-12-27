#ifndef TABLETSETTINGS_H
#define TABLETSETTINGS_H

#include <Core/Types.h>
#include <string>
#include <vector>

/**
 * @brief The graphics tablet settings chosen in System Settings (Tablet), applied as soon as they change.
 *
 * Read from `$XDG_CONFIG_HOME/cz-crystals/tablet.conf` (`~/.config/cz-crystals/tablet.conf` by
 * default), written by System Settings (see its TabletSettings, keep both in sync), and watched. The
 * same for all tablets:
 *
 * - Display: the name of the output tablets cover (e.g. DP-1), used the next time the pen comes near.
 *   Empty (the default) or not connected: the one the cursor is on.
 * - KeepProportions (false by default): only the centered part of the tablet with the shape of the
 *   screen is used, so a circle drawn on it is a circle.
 * - TipFeel (-1: soft … 1: firm, 0 by default): how firmly pens have to be pressed.
 * - LowerButton and UpperButton: what the buttons of pens do, `RightClick` and `MiddleClick` by default.
 * - PadButton1, PadButton2...: what the buttons of the pad do, `App` by default.
 *
 * Buttons can be:
 *
 * - `App`: sent to the app as they are.
 * - `RightClick`, `MiddleClick`: only those of pens.
 * - `Expose`, `ShowDesktop`, `Launchpad`.
 * - `Keys` and the evdev codes of the keys, pressed until the button is released (e.g. `Keys 29 44`: Ctrl+Z).
 * - `None`: nothing.
 */
class TabletSettings
{
public:
    /// What a button does.
    struct Action
    {
        enum Type { App, RightClick, MiddleClick, Expose, ShowDesktop, Launchpad, Keys, None };
        Type type { App };
        std::vector<UInt32> keys; ///< With Keys
    };

    /// Reads them, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    static const std::string &Display() noexcept;
    static bool KeepProportions() noexcept;

    /// What a measured pressure becomes, both from 0 to 1.
    static Float32 Pressure(Float32 measured) noexcept;

    /// @param code BTN_STYLUS (the lower one) or BTN_STYLUS2.
    static const Action &PenButton(UInt32 code) noexcept;

    /// @param index From 0.
    static const Action &PadButton(UInt32 index) noexcept;
};

#endif // TABLETSETTINGS_H
