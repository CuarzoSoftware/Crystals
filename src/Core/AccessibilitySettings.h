#ifndef ACCESSIBILITYSETTINGS_H
#define ACCESSIBILITYSETTINGS_H

#include <Core/Types.h>

/**
 * @brief The accessibility settings chosen in System Settings (Accessibility), applied as soon as
 *        they change.
 *
 * Read from `$XDG_CONFIG_HOME/cz-crystals/accessibility.conf` (`~/.config/cz-crystals/accessibility.conf`
 * by default), written by System Settings (see its AccessibilitySettings, keep both in sync), and
 * watched:
 *
 * - ScrollZoom (false by default): scrolling while holding ZoomModifier zooms the screen under the
 *   cursor in and out (see Zoom). Turned off, the zoomed screens go back to normal.
 * - ZoomModifier: `Super` (the default), `Control` or `Alt`.
 */
class AccessibilitySettings
{
public:
    enum class Modifier { Control, Alt, Super };

    /// Reads them, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    static bool ScrollZoom() noexcept;
    static Modifier ZoomModifier() noexcept;
};

#endif // ACCESSIBILITYSETTINGS_H
