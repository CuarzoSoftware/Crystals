#ifndef EXPOSE_H
#define EXPOSE_H

#include <Core/Types.h>
#include <Core/CZObject.h>
#include <Core/CZWeak.h>
#include <Core/CZSpringAnimation.h>
#include <Core/CZLinearAnimation.h>
#include <unordered_map>
#include <unordered_set>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKImage.h>
#include <AK/Nodes/AKSolidColor.h>
#include <AK/Nodes/AKOutline.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <AK/Effects/AKEdgeShadow.h>
#include <AK/Effects/AKBackgroundBoxShadowEffect.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKFontIcon.h>
#include <Effects/Snapshot.h>
#include <Core/CZTimer.h>
#include <chrono>
#include <memory>
#include <vector>

/**
 * @brief Exposé (like macOS Mission Control): every window of the workspace shown, at once.
 *
 * Only on the output the cursor is on when it opens (output()): the others are left as they are
 * (their windows, top bars, docks, input).
 * On every output, the windows of each desktop workspace shrink and move so all of them fit without
 * overlapping (keeping roughly where they were). Fullscreen workspaces are shown as they are (their
 * window, dialogs and popups, live), only in the bar's thumbnails too. Meanwhile and a bar with a blurred background slides down
 * from the top with a thumbnail of each workspace (see Workspaces).
 *
 * - A group of tabs (see Tabs) is a single window: its shown one with the tab bar above it. Dragged
 *   to another desktop, or closed with its button, all its windows are.
 *
 * - Opened by a three finger swipe up (following the fingers) or Ctrl+Super+Up.
 * - Closed by a swipe down, Ctrl+Super+Up/Down, Escape, or clicking: a window (activated), a
 *   workspace thumbnail or nowhere. A thumbnail grows from the bar until it fills the screen,
 *   becoming that workspace (switched to right away, hidden meanwhile, see Workspaces::jumpTo());
 *   the current one's just closes it.
 * - Closed too by a window activated from outside (e.g. from the dock), like clicking it. A new one
 *   isn't animated: it shows up in its place, on top, while the others go back (see LeaveForNew()).
 * - Hovering a window outlines it (its geometry, not client-drawn shadows) and shows a close button
 *   on its corner (asks it to close); dragging it onto another desktop's thumbnail moves it there
 *   (elsewhere: back where it was). Dragged, it stays opaque, and near the bar it shrinks (around
 *   the pointer) to the size it has in the thumbnails, as in macOS. Dropped on a thumbnail, it flies
 *   to where it's shown in it, and only then moves there (see DropMs).
 * - A sideways three finger swipe (or Ctrl+Super+Left/Right) switches workspaces meanwhile: each
 *   workspace's windows are laid out on their own and slide with it (the bar stays, its outline
 *   follows the current one).
 * - Workspaces' thumbnails can be dragged along the bar to reorder them, the current one's too (the
 *   first desktop stays first); a click (no drag) grows into the workspace.
 * - A plus button on the right of the bar adds a desktop workspace: hovering it peeks the new
 *   desktop in from the edge, a click grows it into the last slot (the others making room).
 * - Too many workspaces to fit beside the plus button: the thumbnails get smaller (the bar keeps its
 *   height), see ThumbsLayout().
 * - Hovering a workspace's thumbnail, or the bar above or below it (not the first desktop's), shows a
 *   close button on its corner: the workspace
 *   is removed, its window leaving fullscreen (back to the desktop). The desktop can't be removed.
 *   Its thumbnail just goes: the others move (and resize) to stay centered, as in macOS (see
 *   BarMoveMs; also when a workspace goes away by itself, e.g. its window left fullscreen).
 * - The dock keeps working: it's shown while Exposé is (Shelf hides it again if it auto-hides),
 *   told through the session bus (org.cuarzo.Crystals ExposeChanged(b shown, s output name) on
 *   /org/cuarzo/Crystals, the dock of that output),
 *   and windows are laid out above it. The top bars fade out as the workspace bar comes in.
 *
 * The windows are shown through snapshots (see Snapshot), taken again whenever they draw, so they
 * stay live: the outputs keep repainting meanwhile and the hidden windows keep getting their frame
 * callbacks (see Output::paintGL()). The windows themselves are hidden meanwhile.
 *
 * Main thread, except the drawing (animation steps), as other effects.
 */
class Expose final : public CZObject
{
public:
    /// Swipe distance (touchpad units) to open/close it all the way.
    static constexpr Float64 SwipeDistance { 320.0 };

    /// Spring of the opening/closing (critically damped, see CZSpringAnimation), and following the
    /// fingers.
    static constexpr Float64 SpringStiffness { 13000.0 };
    static constexpr Float64 CloseStiffness { 19000.0 }; // Closing is a bit faster
    static constexpr Float64 SwipeFollowStiffness { 70000.0 };

    /// Frames everything holds still when a new window closes it (see LeaveForNew()): the first ones
    /// with it are slow (it's drawing for the first time, the GPU was idle), and the spring moves the
    /// most right after starting.
    static constexpr Int32 NewWindowDelay { 3 };

    /// A workspace thumbnail growing until it fills the screen (faster than opening/closing).
    static constexpr Float64 ZoomStiffness { 22000.0 };

    /// Layout: space around/between windows, workspace bar thumbnails height (fraction of the
    /// output's) and padding.
    static constexpr Int32 WindowGap { 28 };
    static constexpr SkScalar ThumbHeight { 0.075f };

    /// Resolution (fraction of the window's) of the snapshots only shown in the bar's thumbnails:
    /// twice what the thumbnails show.
    static constexpr SkScalar ThumbDetail { ThumbHeight * 2.f };
    static constexpr Int32 BarPadding { 22 };
    // The workspace bar's blur: Firmament's top bar material (Marco's MBlurMaterial::MenuBar, keep in sync)
    static constexpr SkScalar BarBlurRadius     { 24.f };
    static constexpr SkScalar BarBlurSaturation { 1.8f };
    static constexpr SkColor  BarBlurTintLight  { 0x99F6F6F6 };
    static constexpr SkColor  BarBlurTintDark   { 0x8C1E1E1E };
    static constexpr Int32 ThumbGap { 18 };
    static constexpr Int32 ThumbOutlineGap { 2 }; // Between a thumbnail and its outline

    /// Whether it's shown (opening, open or closing): input on its output goes to it (but the dock's).
    static bool Active() noexcept;

    /// The output it's shown on (while Active()).
    static Output *ShownOn() noexcept;

    /// How far up the top bars are moved: none while they fade out, above the screen once invisible.
    static Int32 TopbarOffset(const LLayerRole &layerRole) noexcept;

    /// Shadow below the workspaces bar: its height and opacity.
    static constexpr Int32 BarShadow { 8 };
    static constexpr SkScalar BarShadowOpacity { 0.55f };

    /// Close button on the hovered thumbnail's corner.
    static constexpr Int32 CloseSize { 28 };
    static constexpr Int32 CloseShadowPad { 8 }; // Room around it for its shadow's blur

    /// The new desktop peeking in while the plus button is hovered (fraction of a thumbnail shown),
    /// and its growing into the bar once clicked.
    static constexpr SkScalar PeekVisible { 0.45f };
    static constexpr UInt32 AddMs { 320 };

    /// The plus button: just the sign (no circle).
    static constexpr Int32 PlusIconSize { 34 };

    /// A window being dragged shrinks to its size in the thumbnails as the pointer nears the bar:
    /// from this far below the bar (a fraction of its height), fully once over it.
    static constexpr SkScalar DragShrinkReach { 1.5f };

    /// A window dropped on a thumbnail flying to where it'll be shown in it.
    static constexpr UInt32 DropMs { 220 };

    /// The bar's thumbnails moving (and resizing) to their new places once it's rebuilt, e.g. a
    /// workspace removed: the others stay centered.
    static constexpr UInt32 BarMoveMs { 300 };

    /// Whether @p surface is hidden (a window shown through its snapshot).
    static bool HidesSurface(const LSurface *surface) noexcept;

    /// Whether frames of @p surface must keep being requested (its snapshot is redrawn).
    /// Not the hidden tabs of a group (see Tabs): nothing shows them.
    static bool WantsFrames(const LSurface *surface) noexcept;

    /// Opens it if closed (or closing), closes it otherwise.
    static void Toggle() noexcept;

    /**
     * @brief A window was asked to be activated from outside (e.g. clicked or launched from the
     *        dock): if open, closes onto it, like clicking it.
     *
     * @param isNew It's being mapped: not opened again until it's closed (see LeavingForNew()).
     * @return `true` if it closed (it activates and raises @p toplevel), `false` if it wasn't open.
     */
    static bool LeaveFor(ToplevelRole &toplevel, bool isNew = false) noexcept;

    /**
     * @brief A new, activated window is being mapped: if open, closes showing it as usual (live,
     *        where it is, on top of everything of Exposé) while the rest goes back to its place.
     *
     * Before WindowsChanged(): the others aren't laid out again to make room for it. Not for
     * dialogs (hidden with their window) nor fullscreen windows (they get their own workspace).
     *
     * Also while it's being opened by a swipe (dropped) or closing already.
     */
    static void LeaveForNew(ToplevelRole &toplevel) noexcept;

    /// Closing because a new window opened: neither it nor Show Desktop can be shown by the user
    /// until it's done.
    static bool LeavingForNew() noexcept;

    /// Ctrl+Super+Up/Down, Escape. Returns `true` if the key was taken.
    static bool KeyEvent(const CZKeyboardKeyEvent &e) noexcept;

    /// A vertical three finger swipe (see Pointer). Up opens, down closes.
    static void SwipeBegin() noexcept;
    static void SwipeUpdate(const SkPoint &delta) noexcept;
    static void SwipeEnd(bool cancelled) noexcept;

    /// The pointer moved / a button. Return `true` if taken (not over the dock).
    static bool PointerMove() noexcept;
    static bool PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// A surface drew: its window's snapshot is taken again on its output's next frame.
    static void SurfaceDamaged(const LSurface *surface) noexcept;

    /// Takes the snapshots of the windows on @p output that drew (Output::paintGL(), before
    /// rendering; no main thread timer: those can be delayed while the outputs repaint).
    static void ProcessPending(Output &output) noexcept;

    /// Windows were mapped/unmapped/minimized: the layout is rebuilt.
    static void WindowsChanged() noexcept;

    /// Workspaces were removed: rebuilt on the next frame (see ProcessPending(); any thread).
    static void WorkspacesChanged() noexcept;

    /// Some output's workspaces slid (see Workspaces): the layouts slide with them. Only visual.
    static void WorkspacesMoved() noexcept;

    static void Clear() noexcept;

    /**
     * @brief Closes it right away, without animating: the windows and the top bars shown again as
     *        they are, the shell told it's gone (see notify()), then destroyed like Clear().
     *
     * E.g. the session is being left (see SessionState): nothing of it must be left half way.
     */
    static void Reset() noexcept;

    ~Expose();

private:
    struct Window
    {
        CZWeak<ToplevelRole> toplevel;
        Output *output { nullptr };
        size_t workspace { 0 };
        bool laidOut { false };   // The desktop's: moves to a slot of the layout (sliding with it). Otherwise
                                  // (fullscreen workspaces) shown as is, only snapshotted for its thumbnail
        bool dirty { false };     // Drew since its last snapshot
        bool full { false };      // Its snapshot at full resolution: laid out in view (or about to
                                  // be: its thumbnail growing). Otherwise only its thumbnail shows
                                  // it, at ThumbDetail
        SkIRect margins {};       // Shadow room in the image
        SkRect from {}, slot {};  // Its rect on screen and in the layout (title bar + content)
        SkRect shown {};          // Where it's drawn now (see apply())
        SkRect geometry {};       // The window itself within `from` (relative): without client-drawn shadows
        SkRect opaque {};         // Where its snapshot is opaque (see Snapshot::OpaqueRect())
        std::unique_ptr<Snapshot::Cache> cache { std::make_unique<Snapshot::Cache>() }; // Its snapshot, kept between frames (and rebuilds)
        Snapshot::Blur backdrop;  // Drawn under it if its blur wasn't live when Exposé opened (see snapshot())
        AKImage node;             // Moving to its slot
        AKImage thumb;            // In its workspace's thumbnail
    };

    /// Its rects (from, geometry) as the window is now, its slot following (see Window).
    static void UpdateRects(Window &w) noexcept;

    struct Thumb
    {
        size_t workspace { 0 };
        UInt32 desktopId { 0 };             // Its workspace, across rebuilds (indexes change): a desktop's id,
        const void *fullscreen { nullptr }; // or its fullscreen window (only compared)
        SkRect rect {};           // In the bar
        AKContainer box { YGFlexDirectionColumn, false };
        AKSolidColor fill { CZAdaptiveColor(SK_ColorBLACK) }; // Behind (fullscreen ones: black)
        AKImage desktop;          // The desktop picture (desktop workspace)
        AKOutline frame;          // Marks the current one (around it)
        AKImage topbar;           // The top bar (desktop workspace), above its windows, its blur baked in
        SkRect topbarFrom {};     // Where it is on the output
    };

    struct Screen
    {
        Output *output { nullptr };
        SkScalar barHeight { 0.f };
        AKContainer bar { YGFlexDirectionColumn, false };
        AKSolidColor barFill { CZAdaptiveColor(0) };
        AKBackgroundBlurEffect blur;
        AKEdgeShadow shadow { CZEdgeBottom }; // A thin one below the bar
        std::vector<std::unique_ptr<Thumb>> thumbs;

        // On the hovered thumbnail's corner (not the desktop's)
        AKRoundSolidColor closeButton { SK_ColorWHITE, CZBorderRadius::Make(CloseSize / 2) };
        AKFontIcon closeIcon { "close", UInt32(CloseSize * 0.65f), &closeButton };
        AKImage closeShadow;  // Behind it (a blurred circle, see CloseShadowPad)
        size_t hovered { SIZE_MAX };
        SkRect closeRect {};  // In the bar

        // Thumbnail slots (x in the bar, left to right) and their width (see dragTo())
        std::vector<SkScalar> slots;
        SkScalar thumbWidth { 0.f };
        SkScalar thumbHeight { 0.f };
        SkScalar thumbY { 0.f };  // In the bar (smaller ones are centered in its height)

        // The desktop's picture and top bar (for the desktops' thumbnails and the peek)
        std::shared_ptr<RImage> desktopImage, topbarImage;
        SkRect topbarFrom {};

        // Plus button (adds a desktop) and the new desktop peeking in from the right edge
        AKImage plusShadow;
        AKRoundSolidColor plusButton { SK_ColorWHITE, CZBorderRadius::Make(CloseSize / 2) };
        AKFontIcon plusIcon { "add", UInt32(PlusIconSize), &plusButton };
        SkRect plusRect {};   // In the bar
        AKContainer peek { YGFlexDirectionColumn, false };
        AKImage peekDesktop;
        AKImage peekTopbar;
        SkRect peekRect {};   // In the bar (where it peeks)
        bool plusHovered { false };
    };

    Expose() noexcept;
    static Expose *Get(bool create) noexcept;

    void activate() noexcept;
    void deactivate() noexcept;
    void build() noexcept;
    void layoutScreen(Screen &screen) noexcept;

    /// Places the windows of a thumbnail scaled by @p fit (thumbnail / output width).
    void placeThumbWindows(Screen &screen, Thumb &thumb, SkScalar fit) noexcept;

    /// Grows @p thumb from the bar to the whole output (see zoomStep()).
    void zoomInto(Screen &screen, Thumb &thumb) noexcept;
    void zoomStep(Float64 t) noexcept;
    void apply() noexcept;
    void animateTo(Float64 target, Float64 velocity) noexcept;
    void close(ToplevelRole *activate = nullptr) noexcept;
    void snapshot(Window &window) noexcept;

    /// Once closed: the windows' snapshots and everything shown are freed (see ProcessPending()).
    void release() noexcept;

    /// Its output is repainted (nothing of it is shown on the others).
    void repaint() noexcept;

    // Hidden windows are only repainted when they draw: clients that wait for a frame callback
    // without drawing (no damage) get it at this pace
    static constexpr UInt32 HeartbeatMs { 250 };
    CZTimer m_heartbeat;

    /// Tells the dock (Shelf) whether Exposé is showing (once per change).
    void notify(bool shown) noexcept;
    bool m_notified { false };
    std::shared_ptr<CZBus> m_bus; // Kept: the connection closes with its last reference
    Window *windowAt(const SkPoint &pos) noexcept;
    Thumb *thumbAt(const SkPoint &pos, Screen **screen) noexcept;
    Screen *screenOf(const Output *output) noexcept;
    void setHovered(Screen &screen, size_t workspace) noexcept;

    // A thumbnail pressed: a click grows into it, a drag reorders it
    static constexpr SkScalar DragThreshold { 6.f };
    Screen *m_pressScreen { nullptr };
    Thumb *m_pressThumb { nullptr };
    SkPoint m_pressPos {};
    SkScalar m_grabX { 0.f };      // Pointer x inside the thumbnail when pressed
    bool m_dragging { false };
    size_t m_dropSlot { 0 };       // Where it'd go (slot index)
    void dragTo(const SkPoint &pos) noexcept;
    void endPress(bool released) noexcept;

    // Hovered window (outlined) and a window pressed: a click activates it, a drag moves it
    AKOutline m_windowOutline;
    AKImage m_windowCloseShadow;
    AKRoundSolidColor m_windowClose { SK_ColorWHITE, CZBorderRadius::Make(CloseSize / 2) };
    AKFontIcon m_windowCloseIcon { "close", UInt32(CloseSize * 0.65f), &m_windowClose };
    SkRect m_windowCloseRect {};   // Global
    SkRect windowGeometryShown(const Window &w) const noexcept;
    Window *m_hoverWindow { nullptr };
    Window *m_pressWindow { nullptr };
    SkPoint m_windowGrab {};       // Pointer inside it, as a fraction of its rect
    bool m_windowDragging { false };
    Thumb *m_dropThumb { nullptr }; // The desktop's thumbnail it'd go to
    void setHoverWindow(Window *window) noexcept;
    void placeWindowOutline() noexcept;
    void dragWindowTo(const SkPoint &pos) noexcept;
    void endWindowPress(bool released) noexcept;
    SkRect m_dragRect {};          // Where the dragged window is (title bar + content, global)

    /// Places a window that left the layout (dragged or dropped) at @p rect, its shadow scaled with it.
    void placeLoose(Window &w, const SkRect &rect) noexcept;

    // A window dropped on another desktop's thumbnail: flies to where it'll be shown in it (see
    // DropMs), then moves there (finishDrop()). Anything rebuilding meanwhile moves it right away
    Window *m_dropWindow { nullptr };
    UInt32 m_dropDesktopId { 0 };
    SkRect m_dropFrom {}, m_dropTo {};
    CZLinearAnimation m_dropAnim;

    // The bar's thumbnails moving from where they were to where they are once rebuilt (see BarMoveMs)
    struct BarMove { Screen *screen; Thumb *thumb; SkRect from, to; };
    std::vector<BarMove> m_barMoves;
    CZLinearAnimation m_barAnim;
    void barStep(Float64 t) noexcept;
    void finishBarMoves() noexcept; // Right where they go (e.g. one of them grows or is dragged)
    void dropStep(Float64 t) noexcept;
    bool commitDrop() noexcept;   // Moves it (returns false if none was flying)
    void finishDrop() noexcept;   // Moves it and rebuilds

    // Adding a desktop (see the plus button)
    void setPlusHovered(Screen &screen, bool hovered) noexcept;
    void addDesktop(Screen &screen) noexcept;
    void addStep(Float64 t) noexcept;
    Screen *m_addScreen { nullptr };
    std::vector<std::pair<Thumb*, std::pair<SkRect, SkRect>>> m_addMoves; // From/to (smaller if they no longer fit)
    SkRect m_addFrom {}, m_addTo {};
    CZLinearAnimation m_addAnim;
    void placeThumb(Thumb &thumb, SkScalar x) noexcept;

    /// Places @p thumb at @p rect (in the bar), its windows scaled with it (see placeThumbWindows()).
    void placeThumbRect(Screen &screen, Thumb &thumb, const SkRect &rect) noexcept;
    std::vector<Thumb*> shownThumbs(Screen &screen) noexcept;

    bool m_rebuildPending { false };
    std::unordered_map<Int32, std::shared_ptr<RImage>> m_closeShadows; // By scale (see layoutScreen())

    std::vector<std::unique_ptr<Window>> m_windows; // Bottom to top

    // The laid out windows, clipped to the output (sliding workspaces would show them on the
    // outputs next to it): the inner container is offset back, so they're placed in global
    // coordinates. A window being dragged (or activated while closing) leaves it, above the bar.
    AKContainer m_windowsClip { YGFlexDirectionColumn, false };
    AKContainer m_windowsLayer { YGFlexDirectionColumn, false, &m_windowsClip };
    void placeWindowsClip() noexcept;
    void restackWindows() noexcept;

    /// Everything of it below the windows shown as usual (until built again): see LeaveForNew().
    void lowerBelowWindows() noexcept;
    bool m_leavingForNew { false }; // Until deactivated
    // The windows whose blur was shown when Exposé opened: what their blur effect last drew is
    // still what's behind them (see snapshot())
    std::unordered_set<const LSurface*> m_liveBlurs;

    Int32 m_leaveDelay { 0 }; // Frames left until it starts closing (see NewWindowDelay)
    std::vector<std::unique_ptr<Screen>> m_screens;
    bool m_active { false };
    Output *m_output { nullptr }; // Where it's shown (see ShownOn())
    bool m_open { false };          // Where it's going: open or closed
    Float64 m_progress { 0.0 };     // 0: closed, 1: open

    CZSpringAnimation m_spring;

    bool m_swiping { false };
    Float64 m_swipeRaw { 0.0 };
    Float64 m_swipeVelocity { 0.0 };
    std::chrono::steady_clock::time_point m_swipeLast;

    // A thumbnail growing into its workspace (its output's windows stay hidden meanwhile)
    CZSpringAnimation m_zoom;
    Screen *m_zoomScreen { nullptr };
    Thumb *m_zoomThumb { nullptr };
    SkRect m_zoomFrom {};
};

#endif // EXPOSE_H
