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
 * - Margins (true by default): 8 px around and between snapped windows.
 * - Tabs (true by default): see Tabs.
 *
 * Only outer edges snap (an edge shared with another output is crossed as before), and the
 * available area is used, so the menu bar and the dock are never covered. While moving, a preview
 * of where the window would land fades in under it. Letting go there snaps it; a snapped window
 * dragged away gets back the size it had before, under the pointer at the same spot of its title bar.
 * Unless it was maximized or filled the whole area: then it keeps the size it has.
 *
 * The snapped windows of a desktop share a grid, like the cells of a spreadsheet: a line between left
 * and right, and one between top and bottom, in the middle at first. Resizing one by an edge on a line
 * moves the line, and all those at both sides of it are resized along, down to their minimum sizes. One
 * snapped later takes its place in the grid as it is. Resized by another edge it's no longer snapped.
 *
 * A half is shared: when a window is dropped on one of its quarters, the one filling it takes the other
 * quarter, and gets the half back once the other window is closed or taken elsewhere (not if it's just
 * minimized). The other way around, one dropped on a half with a window in a quarter takes the free one.
 * The whole area is shared the same way: when a window is dropped on a side or a corner, the window (or
 * group) filling it takes the other half, until that side is left empty. Not one with the maximized state.
 *
 * Maximizing a group of tabs (see Tabs) fills the available area the same way, whatever the settings:
 * only the size changes, its windows don't get the maximized state. Asked again, it goes back.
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

    /// Whether @p toplevel is snapped and a line of the grid is being moved (see above).
    static bool Resizing(ToplevelRole &toplevel) noexcept;

    /// Something changed that may leave room for a window that shared its half (see above), e.g. another
    /// one went to another workspace, or itself is no longer maximized.
    static void RoomLeft() noexcept;

    /// The whole place of @p toplevel if it's snapped (with the room for the bar of its group). Empty if not.
    static SkIRect Cell(const ToplevelRole &toplevel) noexcept;

    /// Whether the group of @p toplevel fills the available area (maximized, or dragged to the top edge).
    static bool Filled(ToplevelRole &toplevel) noexcept;

    /**
     * @brief Makes the group of @p toplevel fill the available area of the output it's on.
     * @param back Where it goes back to (position, size of the content), its current place if nullptr.
     */
    static void Fill(ToplevelRole &toplevel, const SkIRect *back = nullptr) noexcept;

    /// The group of @p toplevel, filling the area, goes back where it was.
    static void Unfill(ToplevelRole &toplevel) noexcept;

    /// Where the filled group of @p toplevel goes back to, as in Fill(). Empty if it isn't filled.
    static SkIRect FilledFrom(ToplevelRole &toplevel) noexcept;

    /// If @p toplevel is the shown window of a filled group, it fills @p output's current area. Otherwise false.
    static bool KeepFilled(ToplevelRole &toplevel, LOutput *output) noexcept;

    /// @p now takes the place of @p was, another window of its group: it's snapped the same.
    /// @p both: @p was keeps its place too (the group comes apart).
    static void TakesPlace(ToplevelRole &was, ToplevelRole &now, bool both = false) noexcept;

    /// The cursor moved: a move of a window is noticed, and where it would land is shown.
    static void PointerMoved() noexcept;

    /// A button was released: a move may have ended.
    static void PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// @p toplevel is going away.
    static void Removed(ToplevelRole &toplevel) noexcept;
};

#endif // SNAPPING_H
