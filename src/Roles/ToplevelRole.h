#ifndef TOPLEVELROLE_H
#define TOPLEVELROLE_H

#include <Louvre/Roles/LToplevelRole.h>
#include <Core/Types.h>
#include <memory>
#include <chrono>
#include <deque>

class SSD;

/**
 * Server-side decorations (SSD): toplevels get them unless they prefer drawing their own
 * (xdg-decoration). Then the surface position (LSurface::pos()) is the top-left of the whole window,
 * title bar included, and the content sits right below the title bar (rolePos()). Fullscreen
 * toplevels only get a title bar revealed over their content on hover (see SSD), client-side
 * decorated ones too.
 */
class ToplevelRole : public LToplevelRole
{
public:
    ToplevelRole(const void *params) noexcept;
    ~ToplevelRole();

    /// The decorations, if shown.
    SSD *ssd() const noexcept { return m_ssd.get(); }

    /// The desktop workspace it belongs to (see Workspaces): 0 until assigned. Kept while
    /// fullscreen (it goes back there).
    UInt32 desktopId { 0 };

    /// The edges dragged by its last resize session (see Tiling)
    CZBitset<CZEdge> resizeEdges;

    /// Wants the user's attention once mapped (see Attention::Request())
    bool attentionPending { false };

    /// Mapped at least once (see OpenFromIcon)
    bool mappedOnce { false };

    /// Creates/destroys/re-lays out the decorations (mode, state or size changed).
    void updateDecorations() noexcept;

    /// Height above the content taken by the decorations (0 without them).
    Int32 titlebarHeight() const noexcept;

    /// The title bar height once the pending configuration is applied (server-side decorations
    /// configured, not fullscreen): what sizes sent to the client must leave room for.
    Int32 pendingTitlebarHeight() const noexcept;

    /// Where it can go on @p output (global): the available area, less the room above it for the bar of
    /// its group if it has one (see Tabs). Maximized, it fills it.
    SkIRect placeArea(const LOutput *output) const noexcept;

    /// Un-maximizes it keeping its current position and size (e.g. to resize it from there).
    void unmaximizeInPlace() noexcept;

    /**
     * @brief Gives it a size and the place that goes with it, reached once it has drawn at that size
     *        (e.g. resized along with another window, see Tiling and Snapping).
     * @param pos   Of the whole window, its title bar included.
     * @param force Configured even if it's the size it was given last.
     */
    void placeWithSize(SkIPoint pos, const SkISize &size, bool force = false) noexcept;

    /// It's placed another way: not where placeWithSize() was taking it.
    void forgetPlaces() noexcept { m_places.clear(); }

    /// The smallest it can be resized to by hand, its title bar included (all those of its group, see Tabs).
    SkISize leastSize() const noexcept;

    /// Places it on its output once mapped: maximized at the top of the available area, fullscreen
    /// over the output, otherwise centered (title bar included) below the top bar.
    void placeMapped() noexcept;

    SkIPoint rolePos() const override;
    void configureRequest() override;
    void preferredDecorationModeChanged() override;
    // Rejected while fullscreen (or about to be), whoever asks: the client, a dock, the menus...
    void setMaximizedRequest() override;
    void unsetMaximizedRequest() override;
    void setMinimizedRequest() override;    // In a group (see Tabs): the group is
    void unsetMinimizedRequest() override;
    void setFullscreenRequest(LOutput *preferredOutput) override;
    void unsetFullscreenRequest() override;
    void startResizeRequest(const CZEvent &triggeringEvent, CZBitset<CZEdge> edge) override;

    /// From a dock (foreign toplevel) or an activation token: also leaves Exposé onto it.
    void activateRequest() override;

    /// Leaves fullscreen (back to the desktop workspace), optionally without FullscreenAnimation.
    void leaveFullscreen(bool animated) noexcept;
    void titleChanged() override;
    void minimizedChanged() override;
    void appIdChanged() override;
    void stateChanged(CZBitset<Changes> changes, const State &prev) override;

    /// Dock thumbnails (see CaptureManager): a small version of the window, title bar included.
    void imageCaptureFrameRequest(LImageCaptureFrame *frame) override;

    /// Sends the maximized size (the available area minus the title bar) if maximizing/maximized.
    void configureMaximizedSize() noexcept;

    /**
     * @brief Keeps it inside @p output's available area (e.g. the output was rotated, a panel
     *        appeared): fullscreen ones get the output's size, maximized ones its available area,
     *        and floating ones are shrunk if they don't fit and moved in, title bar included, so
     *        they're always reachable. Not while being moved or resized.
     */
    void keepReachable(LOutput *output) noexcept;

    /// Minimized, or waiting in the dock with its group (see Tabs::Minimized()): not seen anywhere.
    bool putAway() const noexcept;

    /// Its client only allows one width or one height (e.g. dialogs): it can't fill a place given to it.
    bool fixedSize() const noexcept;

private:
    DecorationMode wantedDecorationMode() const noexcept;
    bool fullscreenLocked() const noexcept { return pendingConfiguration().windowState.has(CZWinFullscreen); }

    void configureAvailableBounds() noexcept;

    /// Before its first buffer: on the output it will be placed on, and only there (see configureRequest()).
    void enterTargetOutput() noexcept;

    /**
     * Shortly after appearing, some clients size themselves for the whole available area and only
     * then switch to server-side decorations, so the title bar pushes their content past the
     * bottom of the screen. While young (FitWindowMs), a decorated window that doesn't fit is
     * configured again to fit (and centered once it does).
     */
    void fitIfYoung() noexcept;
    std::chrono::steady_clock::time_point m_created { std::chrono::steady_clock::now() };
    UInt32 m_fitAttempts { 0 };
    bool m_fitPending { false }; // Configured to fit: place it again once the new size arrives
    void enforceMinSize() noexcept;

    // Where it goes once it applies the configuration with that serial (see placeWithSize())
    struct Place { UInt32 serial; SkIPoint pos; };
    std::deque<Place> m_places;
    void reachPlace() noexcept;

    /**
     * Out of fullscreen: back at prevRect (see leaveFullscreen()), kept reachable on the output it
     * returned to once the client has its new size (it may first commit the state at its old,
     * fullscreen size; fitting that would push it to the corner and shrink it).
     */
    void restoredFromFullscreen() noexcept;
    bool m_restoringFromFullscreen { false };
    bool m_minSizeRequested { false };
    bool m_openedMaximized { false }; // It never had another size: prevRect isn't its choice
    std::unique_ptr<SSD> m_ssd;
};

#endif // TOPLEVELROLE_H
