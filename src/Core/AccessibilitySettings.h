#ifndef ACCESSIBILITYSETTINGS_H
#define ACCESSIBILITYSETTINGS_H

#include <Core/Types.h>
#include <CZ/Settings/CZConfigAccessibility.h>

/**
 * @brief The accessibility settings chosen in System Settings (Accessibility), applied as soon as
 *        they change.
 *
 * Read from `$XDG_CONFIG_HOME/cz-crystals/accessibility.conf` (`~/.config/cz-crystals/accessibility.conf`
 * by default), written by System Settings (see its AccessibilitySettings; both use CZConfigAccessibility), and
 * watched:
 *
 * - ScrollZoom (false by default): scrolling while holding ZoomModifier zooms the screen under the
 *   cursor in and out (see Zoom). Turned off, the zoomed screens go back to normal.
 * - ZoomModifier: `Super` (the default), `Control` or `Alt`.
 * - ReduceTransparency (false by default): apps get no background blur (both protocols, see
 *   SurfaceBlurManager), so their menus, bars and sidebars are opaque. Applied to the windows
 *   already open too. Crystals' own blur (Exposé's bar, the volume HUD, the screenshot UI...) is
 *   opaque too.
 * - OnlyNewDamage (false by default): for debugging, each frame is cleared to black and only what
 *   changed since the previous one is rendered (see Output::paintGL()).
 * - DebugShortcuts (true by default): the shortcuts for development (Ctrl+Shift+Esc, Ctrl+Shift+T,
 *   Super+M and F1, see Keyboard). Turned off, apps get those keys and nothing else happens.
 */
class AccessibilitySettings
{
public:
    using Modifier = CZConfigAccessibility::Modifier;

    /// Reads them, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    static bool ScrollZoom() noexcept;
    static Modifier ZoomModifier() noexcept;
    static bool ReduceTransparency() noexcept;
    static bool OnlyNewDamage() noexcept;
    static bool DebugShortcuts() noexcept;
};

#endif // ACCESSIBILITYSETTINGS_H
