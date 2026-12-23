#ifndef TILING_H
#define TILING_H

#include <Core/Types.h>
#include <Core/CZWeak.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <CZ/skia/core/SkRect.h>

/**
 * @brief Automatic tiling: windows share the available area of their desktop without overlapping.
 *
 * Off unless `$XDG_CONFIG_HOME/cz-crystals/tiling.conf` (`~/.config/cz-crystals/tiling.conf` by
 * default) says `Enabled=true`. The file is watched, changes apply right away:
 *
 * - Enabled (false by default).
 * - Gap (logical px between tiles, 2 by default) and GapHiddenOnSingle (true by default: a window
 *   alone on its desktop gets the whole area).
 * - Float=<app id>|<title>, any number of them: windows left alone. A rule matches a window whose
 *   app id contains <app id> and, if <title> isn't empty, whose title contains one of its comma
 *   separated parts (`!part`: doesn't contain it).
 *
 * The layout of each desktop of each output is a tree: a leaf is a window, an inner node splits
 * its room between its children, side by side or one above the other, each with a share of it.
 * A new window takes half of the room of the window active on its desktop (beside it if that's
 * wider than tall, else below it). A window going away gives its room back.
 *
 * Tiled: mapped windows of a desktop that can be resized and aren't dialogs (children of another
 * window), minimized or floated by a rule. Maximized and fullscreen ones keep their place in the
 * tree and are left alone until restored.
 *
 * Dragging a tiled window shows where it would land: the outer quarter of the tile under the cursor
 * means beside, above or below it, its middle swaps both windows.
 *
 * Resizing one by an edge resizes the others along: all those past that edge in its row (or column)
 * make room for it, or take what it gives, in proportion to their sizes and down to their minimum
 * ones. Edges at the end of the screen don't move.
 */
class Tiling
{
public:
    /// Reads the settings, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;
    static bool Enabled() noexcept;

    /// Whether @p toplevel has a tile (snapping leaves those to tiling).
    static bool Tiled(ToplevelRole &toplevel) noexcept;

    /// Something about @p toplevel changed (mapped, minimized, its desktop, its state): it's tiled,
    /// untiled or moved to its desktop's tree as needed.
    static void Check(ToplevelRole &toplevel) noexcept;

    /// Its title changed: a window floated by a title rule is decided again.
    static void TitleChanged(ToplevelRole &toplevel) noexcept;

    /// @p toplevel is going away.
    static void Removed(ToplevelRole &toplevel) noexcept;

    /// The window new ones are placed beside.
    static void Activated(ToplevelRole *toplevel) noexcept;

    /// Every tree is laid out again (e.g. an available area changed).
    static void LayoutAll() noexcept;

    /// Whether @p toplevel is a tile whose size may be changing with a tiled window being resized.
    static bool Resizing(const ToplevelRole &toplevel) noexcept;

    /// @p toplevel applied a configuration: resized along with another one, it goes to the place for that size.
    static void Committed(ToplevelRole &toplevel) noexcept;

    /// Outputs were added or removed: every window is decided again.
    static void OutputsChanged() noexcept;

    /// The cursor moved: a move or resize of a tiled window is noticed, and the place a dragged
    /// window would land is shown.
    static void PointerMoved() noexcept;

    /// A button was released: a drag or resize may have ended.
    static void PointerButton(const CZPointerButtonEvent &e) noexcept;
};

#endif // TILING_H
