#ifndef TABS_H
#define TABS_H

#include <Core/Types.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <CZ/skia/core/SkRect.h>
#include <vector>

/**
 * @brief Window tabs: a window dropped on another's title bar joins it, both sharing one place.
 *
 * Off unless `Tabs=true` in windows.conf (see Snapping). Only a drop makes tabs: while moving a
 * window, the title bar of the window under the pointer is outlined; letting go there groups them.
 *
 * A group shows one window at a time, its tabs on a bar above it in the menu bar's material: 34 px,
 * its four corners round as the windows', 4 px apart from the window (and from the menu bar, when snapped at
 * the top of the screen). First the window buttons, above the window's own and looking like them:
 * close acts on the shown window, minimise on the whole group. The tabs share the rest, inset by
 * 4 px, the shown one lighter.
 *
 * - Clicking a tab shows its window at the same place and size. The others are parked away (not
 *   drawn, no input), like windows of a workspace out of view. They get the size of the
 *   shown one when it changes (once the resize ends, if it's by hand), so they're ready at it.
 * - Maximizing any window of a group makes the group fill the available area, the bar above its
 *   windows: like dragging it to the top of the screen, they don't get the maximized state, only
 *   the size (see Snapping::Fill()). The group goes there once the shown one has drawn at that size
 *   (see PlaceWhenReady()). Maximizing again takes it back. A maximized window that gets
 *   tabs loses the state and fills the area this way.
 * - A window asking to be fullscreen leaves its group (see TakeOut()), the group stays. Out of
 *   fullscreen it's a window on its own, where the group was.
 * - Dragging a tab along the bar reorders it: the others slide aside of where it would land.
 *   Dragging it out of the bar takes its window out of the group, under the pointer, still moving.
 *   Dragging the bar elsewhere moves the shown window, and the group with it.
 * - Minimising any window of a group minimises the group, never its windows: they don't get the
 *   minimised state (so docks don't list them as minimised), they're all parked and hidden with their
 *   dialogs (see Minimized()). The group waits in the dock as one item: Shelf is told its windows
 *   (app ids and titles), and tells where that item is, for the animation (see ShellBus). A click on
 *   it brings the group back. So does activating any of its windows another way (its app's icon in
 *   the dock, the window switcher), with that one shown. With one window left it's no longer a
 *   group: that one is minimised to the dock on its own.
 * - A title cut short shows whole under its tab once the pointer rests there.
 * - Activating a window of a group (the window switcher, the dock) shows its tab.
 * - Exposé and Show Desktop show a group as one window: the shown one with the bar above it. In
 *   Exposé it's moved to another desktop, or closed, whole.
 * - Closing a window closes only its tab; with one tab left the bar goes away and the window takes
 *   the whole place again.
 */
class Tabs
{
public:
    static void Clear() noexcept;

    /// Tabs were switched on or off (see Snapping): off, every group comes apart.
    static void SettingsChanged() noexcept;

    /// While moving @p moving: the window whose title bar is under the pointer, and that title bar
    /// (global), or nullptr.
    static ToplevelRole *DropTarget(ToplevelRole &moving, SkIRect *titlebar) noexcept;

    /// @p window was dropped on @p target's title bar: it joins @p target's group (made if needed).
    static void Join(ToplevelRole &window, ToplevelRole &target) noexcept;

    /**
     * @brief Takes @p toplevel out of its group, to go fullscreen: it stays at the group's place (also
     *        a parked one), and the active window if it was.
     * @return Where to put it later: the position, and the size of its content. Empty if it wasn't in a group.
     */
    static SkIRect TakeOut(ToplevelRole &toplevel) noexcept;

    /// Whether @p toplevel is in a group.
    static bool Grouped(const ToplevelRole &toplevel) noexcept;

    /// Every window of @p toplevel's group, the shown one last. Only itself if it isn't in one.
    static std::vector<ToplevelRole*> Members(ToplevelRole &toplevel) noexcept;

    /// The window @p toplevel's group shows. Itself if it isn't in one.
    static const ToplevelRole *Shown(const ToplevelRole &toplevel) noexcept;

    /// Shows the tab of @p toplevel, and activates it. False if it's shown already, or not in a group.
    static bool Select(ToplevelRole &toplevel) noexcept;

    /// Room the bar takes now right above @p toplevel (its gap included): 0 without one.
    static Int32 BarAbove(const ToplevelRole &toplevel) noexcept;

    /// What the bar above @p toplevel shows, as a number: another one once it changes. 0 without one.
    static UInt64 BarSignature(const ToplevelRole &toplevel) noexcept;

    /// The bar's height and its gap, above the shown window of a group that isn't snapped at the top of the screen.
    static Int32 BarHeight() noexcept;

    /// Room a group placed at @p rect (global) leaves above its windows for its bar.
    static Int32 BarSpace(const SkIRect &rect, LOutput *output) noexcept;

    /// The same at the top of the screen (snapped there, or filling it).
    static Int32 TopBarSpace() noexcept;

    /// @p toplevel was raised: the shown window of its group goes back above it.
    static void RaiseShown(ToplevelRole &toplevel) noexcept;

    /// The bar's room changed (e.g. the group was snapped at the top of the screen, or away from it).
    static void SetBarSpace(ToplevelRole &toplevel, Int32 space) noexcept;

    /**
     * @brief Gives the group of @p toplevel, its shown window, another place: it's told its new size
     *        now, and the group stays as it is until it has it. So it never moves at its old size.
     * @param rect The window's, its title bar included (global).
     * @param space See SetBarSpace().
     */
    static void PlaceWhenReady(ToplevelRole &toplevel, const SkIRect &rect, Int32 space) noexcept;

    /// Where the group of @p toplevel, its shown window, is about to go (see PlaceWhenReady()). Empty if it isn't.
    static SkIRect NextPlace(const ToplevelRole &toplevel) noexcept;

    /// The group of @p toplevel no longer goes to the place it was given (see PlaceWhenReady()).
    static void StayHere(ToplevelRole &toplevel) noexcept;

    /**
     * @brief The view of @p surface is about to be rendered apart (see Snapshot): the bar over it, if
     *        any, shows its blur as last on screen (there'd be nothing to blur there).
     * @return Whether it does: then SnapshotEnds() must be called.
     */
    static bool SnapshotBegins(const LSurface &surface, Int32 scale) noexcept;
    static void SnapshotEnds(const LSurface &surface) noexcept;

    /// The smallest content size @p toplevel can be resized to: every window of its group fits in it.
    static SkISize MinSize(const ToplevelRole &toplevel) noexcept;

    /// Parked away while not the shown window of its group, or while the group is minimised, its
    /// dialogs too then (see ToplevelRole::rolePos()).
    static SkIPoint ParkOffset(const LSurface *surface) noexcept;

    /// Whether @p toplevel is a parked window of a group.
    static bool Parked(const ToplevelRole &toplevel) noexcept;

    /// Its size, position, state or title changed: the bar follows, and the parked windows get its size.
    static void Update(ToplevelRole &toplevel) noexcept;

    /// @p toplevel became the active window: shown if parked.
    static void Activated(ToplevelRole *toplevel) noexcept;

    /// @p toplevel is going away.
    static void Removed(ToplevelRole &toplevel) noexcept;

    /// Presses on a bar (true: taken, no one else gets it) and their releases.
    static bool PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// The cursor moved: a tab may be dragged along its bar or out of it, or hovered.
    static void PointerMoved() noexcept;

    /// Whether @p surface is a window of a minimised group, or a dialog of one (see ToplevelRole::putAway()).
    static bool Minimized(const LSurface *surface) noexcept;

    /// Minimises the group of @p toplevel. False if it isn't in one.
    static bool Minimize(ToplevelRole &toplevel) noexcept;

    /**
     * @brief Brings back the minimised group @p toplevel (or the window it's a dialog of) is in, with
     *        it shown. False if there's none.
     * @param activate Activates it too (otherwise only raised, the caller activates it).
     */
    static bool Restore(ToplevelRole &toplevel, bool activate = true) noexcept;

    /// @p toplevel got or lost the minimised state. If it's in a group, the group is minimised
    /// instead and the window loses the state again: true, nothing else to do.
    static bool MinimizedChanged(ToplevelRole &toplevel) noexcept;

    /// Tells the dock again which groups are minimised (it just started, see ShellBus).
    static void AnnounceMinimized() noexcept;

    /// The dock shows the minimised group @p id at @p rect (in the surface it gives its windows' spots on).
    static void SetDockRect(UInt32 id, const SkIRect &rect) noexcept;

    /// Where the dock shows the group of @p toplevel, or did last (see SetDockRect()). Empty if it didn't tell.
    static SkIRect DockRect(const ToplevelRole &toplevel) noexcept;

    /// The dock asks to bring back the minimised group @p id, with its window @p window shown (as
    /// announced, -1: the one it showed), or to close all its windows.
    static void RestoreById(UInt32 id, Int32 window) noexcept;
    static void CloseById(UInt32 id) noexcept;
};

#endif // TABS_H
