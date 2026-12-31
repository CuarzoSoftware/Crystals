#include <Core/SessionLock.h>
#include <cmath>
#include <optional>
#include <Louvre/Cursor/LShapeCursorSource.h>
#include <Louvre/Cursor/LCursor.h>
#include <Core/Events/CZPointerSwipeUpdateEvent.h>
#include <Core/Events/CZPointerMoveEvent.h>
#include <Core/CZCore.h>
#include <AK/AKApp.h>
#include <Seat/TextInput.h>
#include <Seat/SystemSwipe.h>
#include <Seat/Pointer.h>
#include <Seat/Tablet.h>
#include <Seat/Seat.h>
#include <Core/Crystals.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Roles/LLayerRole.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Roles/LSurface.h>
#include <Scene/Scene.h>
#include <Decorations/SSD.h>
#include <Effects/TopbarAutoHide.h>
#include <Core/Workspaces.h>
#include <Core/Snapping.h>
#include <Core/Tabs.h>
#include <Core/Tiling.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Effects/WindowSwitcher.h>
#include <Effects/Zoom.h>
#include <Capture/CaptureUI.h>
#include <Capture/CaptureRequest.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/ScreenRecorder.h>
#include <Capture/MainQueue.h>
#include <Core/TrackpadSettings.h>
#include <Core/MouseSettings.h>
#include <Core/Events/CZPointerScrollEvent.h>
#include <cmath>
#include <Core/Events/CZPointerSwipeBeginEvent.h>
#include <Core/Events/CZPointerSwipeEndEvent.h>
#include <Core/Events/CZPointerPinchBeginEvent.h>
#include <Core/Events/CZPointerPinchUpdateEvent.h>
#include <Core/Events/CZPointerPinchEndEvent.h>
#include <Core/ShellBus.h>
#include <Seat/DND.h>
#include <Louvre/Roles/LToplevelMoveSession.h>
#include <Louvre/Roles/LToplevelResizeSession.h>
#include <linux/input-event-codes.h>

void Pointer::SetShape(CZCursorShape shape) noexcept
{
    auto source { cursor()->source() };
    auto shapeSource { source ? source->asShape() : nullptr };

    if (!shapeSource || shapeSource->shape() != shape)
        cursor()->setSource(LShapeCursorSource::MakeShape(shape));

    cursor()->setVisible(true);
}

static bool PointerSessionsActive() noexcept
{
    for (auto *s : seat()->toplevelMoveSessions())
        if (!s->triggeringEvent().isTouchEvent()) return true;

    for (auto *s : seat()->toplevelResizeSessions())
        if (!s->triggeringEvent().isTouchEvent()) return true;

    return false;
}

namespace
{
    // What the pointer is over. The pointers are only compared, never used.
    struct Target
    {
        SkPoint cursor {};
        const void *surface { nullptr };
        SkIPoint surfacePos {};
        const void *ssd { nullptr };
        SSD::Hit::Part part { SSD::Hit::None };
        const void *button { nullptr };
        const void *focus { nullptr };

        bool operator==(const Target &) const noexcept = default;
    };

    Target s_target; // The last one checked
}

static Target CurrentTarget(const LSurface *focus) noexcept
{
    const Seat::SurfaceAtMemo memo;
    Target t;
    t.cursor = cursor()->pos();
    t.focus = focus;

    if (!SessionLockManager::IsLocked())
    {
        // A strip of a window moved aside: no surface gets the pointer
        if (ShowDesktop::Active() && ShowDesktop::PointerMove())
            return t;

        if (const SSD::Hit hit { SSD::HitAt(t.cursor) }; hit.ssd)
        {
            t.ssd = hit.ssd;
            t.part = hit.part;
            t.button = hit.button;
            return t;
        }
    }

    if (const LSurface *surface { seat()->surfaceAt(SkIPoint::Make(SkScalarFloorToInt(t.cursor.x()), SkScalarFloorToInt(t.cursor.y()))) })
    {
        t.surface = surface;
        t.surfacePos = surface->rolePos();
    }

    return t;
}

bool Pointer::HandledAt(const SkPoint &pos) noexcept
{
    return CaptureRequest::Active() || CaptureUI::Active() || Expose::Active() || ShowDesktop::Active() || WindowSwitcher::Active() ||
        SSD::ButtonPressed() || SSD::HitAt(pos).ssd ||
        (FloatingThumbnail::Shown() && FloatingThumbnail::PointerMove(pos));
}

bool Pointer::held() const noexcept
{
    return !pressedButtons.empty() || draggingSurface() || PointerSessionsActive() || seat()->dnd()->dragging() ||
           (focus() && focus()->pointerConstraintEnabled());
}

bool Pointer::targetChanged() noexcept
{
    const Target now { CurrentTarget(focus()) };

    // Checked already. Also when it didn't get the focus (e.g. the floating thumbnail is over it,
    // or its client has no pointer): not insisted on
    if (now == s_target)
        return false;

    // With the cursor still, something moved or changed under it. If it moved, the real movement was
    // handled already: only the focus may be out of date.
    const bool changed { now.focus != now.surface ||
        (now.cursor == s_target.cursor && (now.surface != s_target.surface || now.surfacePos != s_target.surfacePos ||
                                           now.ssd != s_target.ssd || now.part != s_target.part || now.button != s_target.button)) };

    if (!changed)
        s_target = now;

    return changed;
}

void Pointer::outputPainted() noexcept
{
    const bool animating { CZCore::Get()->hasRunningAnimations() };

    if (m_animating && !animating)
        scheduleRefresh();

    m_animating = animating;
}

void Pointer::scheduleRefresh() noexcept
{
    if (m_refreshScheduled)
        return;

    m_refreshScheduled = true;

    MainQueue::Post([]{
        if (auto *pointer { static_cast<Pointer*>(seat()->pointer()) })
        {
            pointer->m_refreshScheduled = false;
            pointer->refresh();
        }
    });
}

void Pointer::refresh() noexcept
{
    if (CaptureRequest::Active() || CaptureUI::Active() || held())
        return;

    // A pen over an app that supports tablets
    if (static_cast<Tablet*>(seat()->tablet())->refresh())
        return;

    // Exposé has its own hover, updated once its windows stop moving
    if (Expose::Active() && !SessionLockManager::IsLocked())
    {
        if (CZCore::Get()->hasRunningAnimations())
            return;
    }
    else if (!targetChanged())
        return;

    const CZPointerMoveEvent e;
    pointerMoveEvent(e);
    s_target = CurrentTarget(focus());
}

void Pointer::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    // Zoomed (see Zoom): the cursor moves as fast on screen as without zoom, and the magnified part
    // follows it (see Output::paintGL(), also when the cursor is hidden). Not slowed with a pen or a
    // finger: the cursor goes to the point they are at.
    static bool slowed { false };

    if (const Float32 factor { Zoom::CursorFactor() }; factor > 1.f && !slowed)
    {
        CZPointerMoveEvent slow { e };
        if (!e.pen && !e.touchId)
            slow.delta.scale(1.f / factor);

        slowed = true;
        pointerMoveEvent(slow);
        slowed = false;

        if (cursor()->output())
            cursor()->output()->repaint();

        return;
    }

    // Locked: only the lock surfaces get it (Louvre's default, see Seat::surfaceAt())
    if (SessionLockManager::IsLocked())
    {
        LPointer::pointerMoveEvent(e);

        if (!focus())
            SetShape(CZCursorShape::Default);

        return;
    }

    // An app asks to capture the screen: the question takes the pointer (see CaptureRequest)
    if (CaptureRequest::TakesPointer())
    {
        cursor()->move(e.delta.x(), e.delta.y());
        setFocus(nullptr);
        SetShape(CZCursorShape::Default);
        CaptureRequest::PointerMove();
        cursor()->repaintOutputs(true);
        return;
    }

    // The screenshot interface takes the pointer (see CaptureUI)
    if (CaptureUI::Active())
    {
        cursor()->move(e.delta.x(), e.delta.y());
        setFocus(nullptr);
        CaptureUI::PointerMove(cursor()->pos());
        cursor()->repaintOutputs(true);
        return;
    }

    // Once the cursor moved: they look at where it is
    struct WindowsAtExit
    {
        ~WindowsAtExit()
        {
            Tiling::PointerMoved();   // A tiled window being dragged: where it would land is shown
            Snapping::PointerMoved(); // A window dragged to an edge: where it would land is shown
            Tabs::PointerMoved();     // A tab dragged along its bar or out of it, or a bar hovered
        }
    } windowsAtExit;

    // The floating thumbnail (after a screenshot) takes it while over it or dragged (see FloatingThumbnail)
    if (FloatingThumbnail::Shown() && !draggingSurface() && !PointerSessionsActive() && !seat()->dnd()->dragging())
    {
        const SkPoint prev { cursor()->pos() };
        cursor()->move(e.delta.x(), e.delta.y());

        if (FloatingThumbnail::PointerMove(cursor()->pos()))
        {
            cursor()->repaintOutputs(true);
            setFocus(nullptr);
            SetShape(CZCursorShape::Default);
            return;
        }

        cursor()->setPos(prev);
    }

    // Top bars hidden by fullscreen windows: revealed at the top edge, hidden when left. Dragging
    // something over the windows moved aside by Show Desktop brings them back (to take the drop).
    struct AtExit
    {
        ~AtExit()
        {
            TopbarAutoHide::PointerMoved();

            if (seat()->dnd()->dragging())
                ShowDesktop::DragMoved();
        }
    } atExit;

    // The surface under the cursor is asked for more than once below (Exposé, Show Desktop, the
    // decorations, Louvre's default): found once. Until Louvre's default is done (nothing maps,
    // moves or restacks surfaces before that).
    std::optional<Seat::SurfaceAtMemo> memo { std::in_place };

    // Exposé takes the pointer (but over the dock): no client gets it
    if (Expose::Active() && !draggingSurface() && !seat()->dnd()->dragging())
    {
        const SkPoint prev { cursor()->pos() };
        cursor()->move(e.delta.x(), e.delta.y());

        if (Expose::PointerMove())
        {
            cursor()->repaintOutputs(true);
            setFocus(nullptr);
            SetShape(CZCursorShape::Default);
            return;
        }

        cursor()->setPos(prev);
    }

    // Show Desktop: the strips of the windows moved aside take no input but clicks (see ShowDesktop)
    if (ShowDesktop::Active() && !draggingSurface() && !PointerSessionsActive() && !seat()->dnd()->dragging())
    {
        const SkPoint prev { cursor()->pos() };
        cursor()->move(e.delta.x(), e.delta.y());

        if (ShowDesktop::PointerMove())
        {
            cursor()->repaintOutputs(true);
            setFocus(nullptr);
            SSD::PointerMotion({});
            SetShape(CZCursorShape::Default);
            return;
        }

        cursor()->setPos(prev);
    }

    auto kay { AKApp::Get() };
    auto scene { GetScene()->scene };

    // Louvre only knows surfaces: over decorations it'd focus the surface behind them. Check where the
    // cursor lands first (unless something holds the pointer: a drag, a move/resize, a constraint).
    SSD::Hit decoration;

    // A window button held down holds the pointer too (no surface gets it until released).
    const bool buttonPressed { SSD::ButtonPressed() };

    if (!draggingSurface() && !PointerSessionsActive() && !seat()->dnd()->dragging() &&
        !(focus() && focus()->pointerConstraintEnabled()))
    {
        const SkPoint prev { cursor()->pos() };
        cursor()->move(e.delta.x(), e.delta.y());
        decoration = SSD::HitAt(cursor()->pos());

        if (decoration.ssd || buttonPressed)
        {
            cursor()->repaintOutputs(true);
            setFocus(nullptr);
        }
        else
            cursor()->setPos(prev);
    }

    if (!decoration.ssd && !(buttonPressed && !focus()))
        LPointer::pointerMoveEvent(e);

    memo.reset();

    // Decorations: hover looks and cursor, handled here (never through Kay events).
    if (const auto shape { SSD::PointerMotion(decoration) })
    {
        SetShape(*shape);
        return;
    }

    if (buttonPressed)
    {
        SetShape(CZCursorShape::Default);
        return;
    }

    e.pos = cursor()->pos();
    kay->core()->sendEvent(e, *kay);

    // Drags show what dropping would do
    if (auto *dnd { static_cast<DND*>(seat()->dnd()) }; dnd->setsCursor())
    {
        dnd->updateCursor();
        return;
    }

    // Keep the client surface cursor
    if (focus())
        return;

    // Otherwise use the focused node cursor
    if (auto *node = scene->pointerFocus())
    {
        // Decorations (e.g. while moving/resizing from them): the closest cursor up the tree.
        if (SSD::IsDecoration(node))
            while (!node->cursor() && node->parent())
                node = node->parent();

        if (node->cursor())
            SetShape(*node->cursor());
        else
            cursor()->setVisible(false);
    }
}

void Pointer::setCursorRequest(std::shared_ptr<LCursorSource> source) noexcept
{
    if (!static_cast<DND*>(seat()->dnd())->setsCursor())
        LPointer::setCursorRequest(source);
}

void Pointer::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    // A drag or resize of a tiled window may end with this release
    Tiling::PointerButton(e);
    Snapping::PointerButton(e);

    // What's under the cursor is checked again once a release was handled (sent to the clients),
    // never on a press: a press may hide what it pressed (a menu, a window), and its release goes
    // where the press went, not to what's behind it.
    struct RefreshAfterRelease
    {
        Pointer *pointer;
        bool released;
        ~RefreshAfterRelease() { if (released) pointer->scheduleRefresh(); }
    } refreshAfter { this, !e.pressed };

    if (SessionLockManager::IsLocked())
    {
        LPointer::pointerButtonEvent(e);
        return;
    }

    // Shown in screen recordings
    ScreenRecorder::PointerButton(e.pressed);

    // The question about an app that asks to capture the screen
    if (CaptureRequest::PointerButton(e))
        return;

    // The screenshot interface, the floating thumbnail
    if (CaptureUI::PointerButton(e))
        return;

    if (!seat()->dnd()->dragging() && !draggingSurface() && FloatingThumbnail::PointerButton(e, cursor()->pos()))
        return;

    // Also for what doesn't reach a surface: title bars, tabs, Exposé...
    if (e.pressed)
        TextInput::Clicked(focus());

    // The window switcher's strip: an icon chooses that window, a click outside closes it
    if (WindowSwitcher::PointerButton(e))
        return;

    if (!seat()->dnd()->dragging() && !draggingSurface() && Expose::PointerButton(e))
        return;

    // A strip of a window moved aside by Show Desktop: that window comes back, activated
    if (!seat()->dnd()->dragging() && !draggingSurface() && ShowDesktop::PointerButton(e))
        return;

    if (!focus() && !seat()->dnd()->dragging())
    {
        // Move/resize sessions (e.g. started from the decorations): stopped here, as the release may not
        // reach Louvre.
        if (!e.pressed && e.button == BTN_LEFT)
        {
            for (auto it = seat()->toplevelResizeSessions().begin(); it != seat()->toplevelResizeSessions().end();)
                it = (*it)->triggeringEvent().isTouchEvent() ? std::next(it) : (*it)->stop();

            for (auto it = seat()->toplevelMoveSessions().begin(); it != seat()->toplevelMoveSessions().end();)
                it = (*it)->triggeringEvent().isTouchEvent() ? std::next(it) : (*it)->stop();
        }

    }

    // Decorations take their events (activating, moving, resizing the window, its buttons), the
    // surface behind them (or the client) never gets them. Not while a client holds the pointer.
    // A group's tab bar (see Tabs) takes its presses and their releases
    if (!seat()->dnd()->dragging() && !draggingSurface() && Tabs::PointerButton(e))
        return;

    if (!seat()->dnd()->dragging() && !draggingSurface() && SSD::PointerButton(SSD::HitAt(cursor()->pos()), e))
        return;

    // The release of a press whose surface went away (e.g. a menu that closed on the press): no one
    // gets it.
    if (!e.pressed && !focus() && !seat()->dnd()->dragging())
        return;

    LPointer::pointerButtonEvent(e);
    surfaceClicked(focus(), e.button, e.pressed);
    CZCore::Get()->sendEvent(e, *AKApp::Get());
}

void Pointer::surfaceClicked(LSurface *surface, UInt32 button, bool pressed) noexcept
{
    if (pressed)
        TextInput::Clicked(surface);

    // Clicking the desktop deactivates the active toplevel, so the desktop's menus show (like
    // clicking the desktop on macOS makes Finder the active app).
    // Clicking a panel that takes no keyboard input (the top bar, the dock): the active window keeps
    // the keyboard focus (Louvre gives it to whatever is clicked), so it stays active.
    if (pressed && surface)
    {
        LSurface *clicked { surface->parent() ? surface->topmostParent() : surface };

        // What Louvre gave the keyboard to (subsurfaces never get it, their closest ancestor does)
        LSurface *focused { surface };
        while (focused->subsurface() && focused->parent())
            focused = focused->parent();

        // Louvre gives the keyboard on left clicks only: other buttons give it too (and activate the
        // window). Otherwise a right click opening a menu (a popup grabbing the keyboard) gives it
        // back, once closed, to the window that had it before, not to the surface clicked: e.g. the
        // desktop's New Folder or Rename couldn't be typed into until clicked again.
        if (button != BTN_LEFT && !seat()->keyboard()->grab() && seat()->keyboard()->focus() != focused &&
            !focused->isInPopup() &&
            !(clicked->layerRole() && clicked->layerRole()->keyboardInteractivity() == LLayerRole::NoInteractivity))
        {
            seat()->keyboard()->setFocus(focused);

            if (auto *toplevel { focused->toplevel() }; toplevel && !toplevel->isActivated())
                toplevel->configureState(toplevel->pendingConfiguration().windowState | CZWinActivated);
        }

        if (clicked->layerRole() && clicked->layerRole()->keyboardInteractivity() == LLayerRole::NoInteractivity &&
            seat()->keyboard()->focus() == focused && !seat()->keyboard()->grab())
            seat()->keyboard()->setFocus(seat()->activeToplevel() ? seat()->activeToplevel()->surface() : nullptr);
    }

    if (pressed && Crystals::IsDesk(surface))
        GetCompositor()->activateDesk();
    else if (pressed && surface && GetCompositor()->deskActive())
    {
        // Back to a window that may still count as activated (its deactivation not acked yet):
        // activate it again explicitly. The closest one (a popup's window, not its parent's: e.g.
        // a portal's file chooser over another app's window)
        LSurface *window { surface };
        while (!window->toplevel() && window->parent())
            window = window->parent();

        if (auto *toplevel { window->toplevel() })
        {
            toplevel->configureState(toplevel->pendingConfiguration().windowState | CZWinActivated);
            GetCompositor()->deactivateDesk();
            GetCompositor()->updateActiveHeavenClient();
        }
    }
}

void Pointer::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    // The screenshot interface takes the pointer
    if (CaptureRequest::Active() || CaptureUI::Active())
        return;

    // Holding the modifier chosen for zooming (see Zoom)
    if (Zoom::ScrollEvent(e))
        return;

    const Float32 speed { MouseSettings::ScrollSpeed() };
    const bool wheel { e.source == CZPointerScrollEvent::Wheel || e.source == CZPointerScrollEvent::WheelLegacy || e.source == CZPointerScrollEvent::WheelTilt };

    if (!wheel || speed == 1.f)
    {
        LPointer::pointerScrollEvent(e);
        return;
    }

    CZPointerScrollEvent scaled { e };
    scaled.axes.scale(speed);

    // The high resolution steps too (120 per detent); the legacy ones are whole detents
    if (e.source == CZPointerScrollEvent::Wheel)
        scaled.axesDiscrete.set(Int32(std::lround(e.axesDiscrete.x() * speed)), Int32(std::lround(e.axesDiscrete.y() * speed)));

    LPointer::pointerScrollEvent(scaled);
}

// Three finger swipes: the first few units decide which one (see SystemSwipe). Others, and those turned
// off in System Settings (see TrackpadSettings), go to clients.
static SystemSwipe s_swipe;
static bool s_swipeUndecided { false };
static SkPoint s_swipeStart {};
static CZPointerSwipeBeginEvent s_swipeBegin; // Sent to the client if the swipe turns out to be its
static constexpr SkScalar SwipeDecideDistance { 12.f };

void Pointer::pointerSwipeBeginEvent(const CZPointerSwipeBeginEvent &e)
{
    const bool anyEnabled { TrackpadSettings::WorkspaceSwipe() || TrackpadSettings::Expose() || TrackpadSettings::ShowDesktop() };

    if (e.fingers != 3 || !anyEnabled || SessionLockManager::IsLocked())
    {
        LPointer::pointerSwipeBeginEvent(e);
        return;
    }

    s_swipeUndecided = true;
    s_swipeStart = SkPoint::Make(0, 0);
    s_swipeBegin = e;
}

void Pointer::pointerSwipeUpdateEvent(const CZPointerSwipeUpdateEvent &e)
{
    if (s_swipeUndecided)
    {
        s_swipeStart += e.delta;

        if (s_swipeStart.length() < SwipeDecideDistance)
            return;

        s_swipeUndecided = false;

        if (s_swipe.begin(s_swipeStart, { TrackpadSettings::WorkspaceSwipe(), TrackpadSettings::Expose(), TrackpadSettings::ShowDesktop() }))
        {
            s_swipe.update(s_swipeStart);
            return;
        }

        // Turned off: the client's, from its start
        LPointer::pointerSwipeBeginEvent(s_swipeBegin);
        CZPointerSwipeUpdateEvent update { e };
        update.delta = s_swipeStart;
        LPointer::pointerSwipeUpdateEvent(update);
        return;
    }

    if (s_swipe.kind() == SystemSwipe::Kind::None)
        LPointer::pointerSwipeUpdateEvent(e);
    else
        s_swipe.update(e.delta);
}

void Pointer::pointerSwipeEndEvent(const CZPointerSwipeEndEvent &e)
{
    scheduleRefresh();

    // Lifted before moving enough
    if (s_swipeUndecided)
        s_swipeUndecided = false;
    else if (s_swipe.kind() == SystemSwipe::Kind::None)
        LPointer::pointerSwipeEndEvent(e);
    else
        s_swipe.end(e.cancelled);
}

// A four finger pinch being followed: Launchpad's, not the clients'
static bool s_launchpadPinch { false };
static bool s_launchpadPinchDone { false }; // Shown or hidden already: once per pinch
static constexpr Float32 PinchInScale { 0.8f };
static constexpr Float32 PinchOutScale { 1.25f };

void Pointer::pointerPinchBeginEvent(const CZPointerPinchBeginEvent &e)
{
    if (e.fingers != 4 || !TrackpadSettings::Launchpad() || SessionLockManager::IsLocked())
    {
        LPointer::pointerPinchBeginEvent(e);
        return;
    }

    s_launchpadPinch = true;
    s_launchpadPinchDone = false;
}

void Pointer::pointerPinchUpdateEvent(const CZPointerPinchUpdateEvent &e)
{
    if (!s_launchpadPinch)
    {
        LPointer::pointerPinchUpdateEvent(e);
        return;
    }

    if (s_launchpadPinchDone)
        return;

    // The scale is relative to the fingers' distance when the pinch began
    if (e.scale <= PinchInScale)
    {
        s_launchpadPinchDone = true;
        ShellBus::Launchpad(ShellBus::LaunchpadAction::Show);
    }
    else if (e.scale >= PinchOutScale)
    {
        s_launchpadPinchDone = true;
        ShellBus::Launchpad(ShellBus::LaunchpadAction::Hide);
    }
}

void Pointer::pointerPinchEndEvent(const CZPointerPinchEndEvent &e)
{
    scheduleRefresh();

    if (!s_launchpadPinch)
    {
        LPointer::pointerPinchEndEvent(e);
        return;
    }

    s_launchpadPinch = false;
}
