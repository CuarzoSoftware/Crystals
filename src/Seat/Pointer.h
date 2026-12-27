#ifndef POINTER_H
#define POINTER_H

#include <Louvre/Seat/LPointer.h>
#include <Core/Types.h>
#include <Core/CZCursorShape.h>

class Pointer final : public LPointer
{
public:
    using LPointer::LPointer;

    void pointerMoveEvent(const CZPointerMoveEvent &e) override;
    void pointerButtonEvent(const CZPointerButtonEvent &e) override;

    // The wheel scrolls as fast as chosen in System Settings (see MouseSettings)
    void pointerScrollEvent(const CZPointerScrollEvent &e) override;

    // Three finger swipes switch workspaces, open Exposé or show the desktop (see SystemSwipe), others go to clients
    void pointerSwipeBeginEvent(const CZPointerSwipeBeginEvent &e) override;
    void pointerSwipeUpdateEvent(const CZPointerSwipeUpdateEvent &e) override;
    void pointerSwipeEndEvent(const CZPointerSwipeEndEvent &e) override;

    // Pinching with four fingers shows Launchpad, spreading them hides it (see ShellBus::Launchpad()),
    // others go to clients
    void pointerPinchBeginEvent(const CZPointerPinchBeginEvent &e) override;
    void pointerPinchUpdateEvent(const CZPointerPinchUpdateEvent &e) override;
    void pointerPinchEndEvent(const CZPointerPinchEndEvent &e) override;

    /**
     * @brief Something else may be under the still cursor now (a window opened, closed, was raised,
     *        a gesture ended...): checked soon, once however many times it's called. See refresh().
     *
     * Finding what's under the cursor isn't free: called when something happened, not every frame.
     */
    void scheduleRefresh() noexcept;

    /// An output drew a frame: once animations end (workspaces, Exposé, windows...), scheduleRefresh().
    void outputPainted() noexcept;

    /**
     * @brief A button was pressed or released on a surface, once its client got it: activates what was clicked.
     *
     * Also called for pens, whose events don't go through the pointer (see Tablet).
     *
     * @param surface The surface, `nullptr` if it went away.
     */
    void surfaceClicked(LSurface *surface, UInt32 button, bool pressed) noexcept;

    // Not while a drag shows its own (see DND)
    void setCursorRequest(std::shared_ptr<LCursorSource> source) noexcept override;

    /// Whether what's at @p pos is handled here with pointer events (Exposé, the decorations, the screenshot
    /// interface...), not by a client: pens and fingers become the pointer there (see Tablet and Touch).
    static bool HandledAt(const SkPoint &pos) noexcept;

    /// Shows the cursor with a shape of the theme.
    static void SetShape(CZCursorShape shape) noexcept;

private:
    /**
     * @brief Moves the pointer by nothing if what's under it isn't what it was, so that it gets the
     *        focus, the hover looks and the cursor without waiting for a real movement.
     *
     * Not while something holds the pointer (a button, a drag, moving or resizing a window), nor
     * on a press: only once the release was sent (see pointerButtonEvent()).
     */
    void refresh() noexcept;
    bool held() const noexcept;
    bool targetChanged() noexcept;

    bool m_refreshScheduled { false };
    bool m_animating { false }; // In the last frame drawn
};

#endif // POINTER_H
