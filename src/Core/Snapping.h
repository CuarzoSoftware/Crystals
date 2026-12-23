#ifndef SNAPPING_H
#define SNAPPING_H

#include <Core/Types.h>
#include <Core/Events/CZPointerButtonEvent.h>

/**
 * @brief Window snapping: a window dragged to an edge of the screen fills half or a quarter of it.
 *
 * Settings in `$XDG_CONFIG_HOME/cz-crystals/windows.conf` (`~/.config/cz-crystals/windows.conf` by
 * default), watched, changes apply right away (System Settings › Desktop & Dock writes it):
 *
 * - EdgeTiling (true by default): the pointer touching the left or right edge of the screen while
 *   moving a window means that half, within 64 px of a corner (along the edge) that quarter.
 * - MenuBarFill (true by default): touching the top edge (the menu bar) means the whole available area.
 * - AltTiling (true by default): holding Alt while moving a window means the half under the pointer.
 * - Margins (false by default): 8 px around and between snapped windows.
 * - Tabs (true by default): see Tabs.
 *
 * Only outer edges snap (an edge shared with another output is crossed as before), and the
 * available area is used, so the menu bar and the dock are never covered. While moving, a preview
 * of where the window would land fades in under it. Letting go there snaps it; a snapped window
 * dragged away gets back the size it had before, under the pointer at the same spot of its title bar.
 *
 * Windows tiled automatically (see Tiling) are left to it. Fixed size ones (e.g. dialogs) don't snap,
 * nor become tabs.
 */
class Snapping
{
public:
    /// Reads the settings, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    /// Whether windows can be grouped as tabs (the Tabs key).
    static bool TabsEnabled() noexcept;

    /// The cursor moved: a move of a window is noticed, and where it would land is shown.
    static void PointerMoved() noexcept;

    /// A button was released: a move may have ended.
    static void PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// @p toplevel is going away.
    static void Removed(ToplevelRole &toplevel) noexcept;
};

#endif // SNAPPING_H
