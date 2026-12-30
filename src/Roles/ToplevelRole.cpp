#include <Core/SessionLock.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/CZWeak.h>
#include <Roles/ToplevelRole.h>
#include <Core/Attention.h>
#include <Roles/Surface.h>
#include <Effects/MinimizeAnimation.h>
#include <Effects/TopbarAutoHide.h>
#include <Effects/FullscreenAnimation.h>
#include <Core/Workspaces.h>
#include <Core/Snapping.h>
#include <Core/Tabs.h>
#include <Core/Tiling.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Core/Client.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LPointer.h>
#include <Louvre/Seat/LTablet.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Roles/LToplevelMoveSession.h>
#include <Louvre/Roles/LToplevelResizeSession.h>
#include <Louvre/Seat/LOutput.h>
#include <Louvre/Cursor/LCursor.h>
#include <Decorations/SSD.h>
#include <Decorations/SSDTheme.h>
#include <Core/CaptureManager.h>
#include <Effects/SurfaceBlurManager.h>
#include <CZ/skia/core/SkCanvas.h>
#include <Core/Crystals.h>
#include <Core/ShellBus.h>
#include <Louvre/Manager/LImageCaptureSession.h>
#include <Louvre/Manager/LImageCaptureFrame.h>
#include <Louvre/Roles/LSubsurfaceRole.h>
#include <CZ/Ream/RPainter.h>
#include <CZ/Ream/RPass.h>
#include <CZ/Ream/RSurface.h>
#include <functional>
#include <algorithm>
#include <optional>

// Louvre's default constraints, but the bar of its tabs (see Tabs) stays below the top bar too
static LMargins Constraints(const LToplevelRole &toplevel) noexcept
{
    LOutput *output { cursor()->output() };
    LMargins constraints { toplevel.calculateConstraintsFromOutput(output) };

    if (output && Tabs::Grouped(static_cast<const ToplevelRole&>(toplevel)))
    {
        const SkIPoint area { output->pos() + output->availableGeometry().topLeft() };
        constraints.top = area.y() + Tabs::BarSpace(SkIRect::MakePtSize(area, { 1, 1 }), output);
    }

    return constraints;
}

ToplevelRole::ToplevelRole(const void *params) noexcept : LToplevelRole(params)
{
    // Asked before each update: what's set when a session starts is replaced
    moveSession().setOnBeforeUpdateCallback([](LToplevelMoveSession *session) {
        LMargins constraints { Constraints(*session->toplevel()) };
        constraints.bottom = CZEdgeDisabled;
        session->setConstraints(constraints);
    });

    resizeSession().setOnBeforeUpdateCallback([](LToplevelResizeSession *session) {
        const auto &toplevel { static_cast<const ToplevelRole&>(*session->toplevel()) };
        session->setConstraints(Constraints(toplevel));

        // Never smaller than the client asks (nor the others of its group), nor than the decorations allow
        SkISize min { Tabs::MinSize(toplevel) };

        if (toplevel.ssd())
            min = { std::max(min.width(), SSD::MinSize().width()), std::max(min.height(), SSD::MinSize().height()) };

        session->setMinSize(min);
    });
}

ToplevelRole::~ToplevelRole()
{
    Tiling::Removed(*this);
    Tabs::Removed(*this);
    Snapping::Removed(*this); // After its group, snapped the same without it
    Workspaces::Removed(*this);
    m_ssd.reset();

    if (auto *surf { static_cast<Surface*>(surface()) })
        surf->view.setBottomRadius(0);
}

LToplevelRole::DecorationMode ToplevelRole::wantedDecorationMode() const noexcept
{
    // Ours unless the client prefers its own (clients without xdg-decoration stay client-side).
    return preferredDecorationMode() == ClientSide ? ClientSide : ServerSide;
}

bool ToplevelRole::fixedSize() const noexcept
{
    const SkISize min { minSize() }, max { maxSize() };
    return (max.width() != 0 && max.width() == min.width()) || (max.height() != 0 && max.height() == min.height());
}

Int32 ToplevelRole::titlebarHeight() const noexcept
{
    // Fullscreen: the title bar slides over the content when revealed (see SSD)
    return m_ssd && !isFullscreen() ? SSDTheme::TitlebarHeight : 0;
}

Int32 ToplevelRole::pendingTitlebarHeight() const noexcept
{
    // configureDecorationMode() falls back to client-side for clients without xdg-decoration, so the
    // pending mode is what the window will actually get.
    const auto &pending { pendingConfiguration() };
    return pending.decorationMode == ServerSide && !pending.windowState.has(CZWinFullscreen) ? SSDTheme::TitlebarHeight : 0;
}

SkIPoint ToplevelRole::rolePos() const
{
    // Away while its workspace isn't shown (see Workspaces), or while the desktop is (see ShowDesktop)
    return LToplevelRole::rolePos() + SkIPoint::Make(0, titlebarHeight()) + Workspaces::ParkOffset(surface()) +
           ShowDesktop::ParkOffset(surface()) + Tabs::ParkOffset(surface());
}

void ToplevelRole::configureAvailableBounds() noexcept
{
    // The largest size the content may have: the available area minus the title bar.
    LOutput *output { exclusiveOutput() ? exclusiveOutput() : cursor()->output() };

    if (!output)
        return;

    SkISize bounds { output->availableGeometry().size() };
    bounds.fHeight = std::max(1, bounds.height() - pendingTitlebarHeight());
    configureBounds(bounds);
}

SkIRect ToplevelRole::placeArea(const LOutput *output) const noexcept
{
    SkIRect area { SkIRect::MakePtSize(output->pos() + output->availableGeometry().topLeft(), output->availableGeometry().size()) };

    if (Tabs::Grouped(*this))
        area.fTop += Tabs::TopBarSpace();

    return area;
}

void ToplevelRole::configureMaximizedSize() noexcept
{
    const auto &pending { pendingConfiguration() };

    if (!pending.windowState.has(CZWinMaximized) || pending.windowState.has(CZWinFullscreen))
        return;

    if (!exclusiveOutput())
        if (LOutput *output { cursor()->output() })
            setExclusiveOutput(output);

    if (!exclusiveOutput())
        return;

    // The available area holds the title bar too.
    SkISize size { placeArea(exclusiveOutput()).size() };
    size.fHeight = std::max(1, size.height() - pendingTitlebarHeight());
    configureSize(size);
}

void ToplevelRole::enterTargetOutput() noexcept
{
    LOutput *target { exclusiveOutput() ? exclusiveOutput() : cursor()->output() };

    if (!target)
        return;

    // Not still on another one (e.g. where it was before being unmapped), or it would draw at the
    // largest of their scales and again once mapped. Left first: the preferred scale sent is then
    // the target's alone.
    const std::vector<LOutput*> outputs { surface()->outputs().begin(), surface()->outputs().end() };

    for (LOutput *o : outputs)
        if (o != target)
            surface()->sendOutputLeaveEvent(o);

    surface()->sendOutputEnterEvent(target);
}

void ToplevelRole::configureRequest()
{
    // What LToplevelRole::configureRequest() sets, but without entering the cursor's output now:
    // see enterTargetOutput(). The decoration mode, bounds and size are set below.
    configureSize(0, 0);
    configureState(pendingConfiguration().windowState | CZWinActivated);
    configureCapabilities(WindowMenuCap | FullscreenCap | MaximizeCap | MinimizeCap);

    // Before its first buffer, it's only on the output it will be placed on (the cursor's, see
    // placeMapped()), so that it draws its first frame at that output's scale. Told right after
    // this first configure, not before it: Firefox (GTK3) learning a new scale before its first
    // configure shrinks to its minimum size (500x200), and remembers that size.
    if (!surface()->mapped())
    {
        CZWeak<LSurface> surf { surface() };

        CZTimer::OneShot(0, [surf](CZTimer *) {
            if (surf && surf->toplevel() && !surf->mapped())
                static_cast<ToplevelRole*>(surf->toplevel())->enterTargetOutput();
        });
    }

    // Landing in another workspace (e.g. the user is in a fullscreen window's): not activated, its
    // dock icon bounces instead (see Attention). Also a dialog of a window waiting in the menu bar
    // with its group: it's hidden with it
    if (!surface()->mapped() && ((Attention::WouldLeave(*this) && !Attention::IsUserLaunch(appId())) || Tabs::Minimized(surface())))
    {
        configureState(pendingConfiguration().windowState & ~CZWinActivated);
        Attention::Request(*this);
    }

    configureDecorationMode(wantedDecorationMode());
    configureAvailableBounds();

    // Asked to be maximized before mapping (e.g. an app restoring its maximized state): the default
    // configuration lets the client choose its size, give it the maximized one instead.
    configureMaximizedSize();
}

void ToplevelRole::preferredDecorationModeChanged()
{
    // Some clients ask for server-side decorations only after their first configure: maximized
    // ones must shrink to make room for the title bar (or grow back without it).
    const DecorationMode prev { pendingConfiguration().decorationMode };
    configureDecorationMode(wantedDecorationMode());

    if (pendingConfiguration().decorationMode != prev)
    {
        configureAvailableBounds();
        configureMaximizedSize();
    }
}

void ToplevelRole::unsetMaximizedRequest()
{
    if (fullscreenLocked())
        return;

    // Its group, never itself (see setMaximizedRequest())
    if (Tabs::Grouped(*this))
    {
        Snapping::Unfill(*this);
        configureState(pendingConfiguration().windowState); // The client expects an answer
        return;
    }

    LToplevelRole::unsetMaximizedRequest();

    // Only it knows the size it has when it isn't maximized
    if (m_openedMaximized && isMaximized())
        configureSize(0, 0);
}

void ToplevelRole::setMinimizedRequest()
{
    if (fullscreenLocked())
        return;

    if (!Tabs::Minimize(*this))
        LToplevelRole::setMinimizedRequest();
}

void ToplevelRole::unsetMinimizedRequest()
{
    if (!Tabs::Restore(*this))
        LToplevelRole::unsetMinimizedRequest();
}

bool ToplevelRole::putAway() const noexcept
{
    return isMinimized() || Tabs::Minimized(surface());
}

void ToplevelRole::setMaximizedRequest()
{
    if (fullscreenLocked())
        return;

    // In a group: the group fills the available area, its windows don't get the state. They can't
    // tell, so theirs is always a request to maximize (e.g. their own button): again, it goes back
    if (Tabs::Grouped(*this))
    {
        if (Snapping::Filled(*this))
            Snapping::Unfill(*this);
        else
            Snapping::Fill(*this);

        configureState(pendingConfiguration().windowState); // The client expects an answer
        return;
    }

    if (!isMaximized())
        m_openedMaximized = !surface()->mapped();

    LToplevelRole::setMaximizedRequest();
    configureMaximizedSize();
}

void ToplevelRole::setFullscreenRequest(LOutput *preferredOutput)
{
    // Child toplevels (dialogs, etc.) stay with their parent: never fullscreen
    if (surface()->parent())
        return;

    LOutput *output { preferredOutput ? preferredOutput : cursor()->output() };

    if (pendingConfiguration().windowState.has(CZWinFullscreen) || !output)
        return;

    // Out of its group, which stays: later it goes back where the group was, on its own
    const SkIRect back { Tabs::TakeOut(*this) };

    // Snapshot first (as it is), then into its own workspace
    FullscreenAnimation::Begin(*this, true, output);
    LToplevelRole::setFullscreenRequest(output);

    if (!back.isEmpty())
        prevRect = back;

    Workspaces::Sync(*this);
}

void ToplevelRole::unsetFullscreenRequest()
{
    leaveFullscreen(true);
}

void ToplevelRole::startResizeRequest(const CZEvent &triggeringEvent, CZBitset<CZEdge> edge)
{
    if (!resizeSession().isActive())
        resizeEdges = edge;

    LToplevelRole::startResizeRequest(triggeringEvent, edge);
}

void ToplevelRole::activateRequest()
{
    // An app asking to be activated in another workspace: its dock icon bounces instead, unless the
    // user just launched it from the dock (see Attention)
    if (Attention::ActivatingByToken() && Attention::WouldLeave(*this) && !Attention::ConsumeUserLaunch(appId()))
    {
        Attention::Request(*this);
        return;
    }

    // Waiting in the menu bar with its group: it comes back, with this one shown
    Tabs::Restore(*this, false);

    // The windows moved aside come back
    ShowDesktop::WindowActivated(this);

    // Exposé closes onto it, like when it's clicked there (it activates and raises it)
    if (Expose::LeaveFor(*this))
        return;

    LToplevelRole::activateRequest();

    if (!surface()->mapped())
        return;

    /* Shown right away, not once the app answers that it's activated (see stateChanged()): it may take
     * its time (e.g. it's asleep while it isn't seen), or not notice any change if it never got to know
     * it wasn't active anymore. */
    setMinimized(false);
    Tabs::Select(*this); // A hidden tab: its group shows it
    surface()->raise();
    Workspaces::Reveal(*this);

    // Active already, for all it knows: nothing else will change
    if (seat()->activeToplevel() == this)
    {
        if (GetCompositor()->deskActive())
        {
            GetCompositor()->deactivateDesk();
            GetCompositor()->updateActiveHeavenClient();
        }

        ShellBus::HideLaunchpad();

        if (!seat()->keyboard()->grab() && !surface()->hasKeyboardFocus() && !SessionLockManager::IsLocked())
            seat()->keyboard()->setFocus(surface());
    }
}

void ToplevelRole::keepReachable(LOutput *output) noexcept
{
    LSurface *surf { surface() };

    if (!surf || !output || moveSession().isActive() || resizeSession().isActive())
        return;

    const auto &state { pendingConfiguration().windowState };
    const SkIRect avail { placeArea(output) };

    if (state.has(CZWinFullscreen))
    {
        setExclusiveOutput(output);
        surf->setPos(output->pos());
        configureSize(output->size());
        return;
    }

    if (state.has(CZWinMaximized))
    {
        setExclusiveOutput(output);
        surf->setPos(avail.topLeft());
        configureMaximizedSize();
        return;
    }

    // Its group fills the area: the new one
    if (Snapping::KeepFilled(*this, output))
        return;

    // Its group is about to go to another place, inside it
    if (!Tabs::NextPlace(*this).isEmpty())
        return;

    // The size it's about to have if a configuration is on its way (e.g. leaving fullscreen while the
    // top bar comes back: its current size is still the fullscreen one, fitting that would replace
    // the size it's being restored to)
    const auto &pending { pendingConfiguration() };
    const bool awaiting { pending.serial != serial() && !pending.size.isEmpty() };
    const SkISize size { awaiting ? pending.size : windowGeometry().size() };

    if (size.isEmpty() || avail.isEmpty())
        return;

    // The whole window (title bar included) inside the available area, shrunk if needed
    const Int32 titlebar { pendingTitlebarHeight() };
    const SkISize fit { std::min(size.width(), avail.width()), std::max(1, std::min(size.height(), avail.height() - titlebar)) };

    if (fit != size)
        configureSize(fit);

    const SkIPoint pos {
        std::clamp(surf->pos().x(), avail.x(), std::max(avail.x(), avail.right() - fit.width())),
        std::clamp(surf->pos().y(), avail.y(), std::max(avail.y(), avail.bottom() - fit.height() - titlebar)) };

    if (pos != surf->pos())
        surf->setPos(pos);
}

void ToplevelRole::leaveFullscreen(bool animated) noexcept
{
    if (!pendingConfiguration().windowState.has(CZWinFullscreen))
        return;

    // Where it goes back to (prevRect, see LToplevelRole): inside the available area, title bar
    // included. E.g. an app that started fullscreen has none (or the whole area, which the title
    // bar would push past the bottom).
    if (LOutput *output { exclusiveOutput() ? exclusiveOutput() : cursor()->output() })
    {
        const SkIRect avail { placeArea(output) };
        const Int32 titlebar { pendingConfiguration().decorationMode == ServerSide ? SSDTheme::TitlebarHeight : 0 };
        SkISize size { prevRect.size() };

        if (size.isEmpty())
            size = SkISize::Make(avail.width() * 2 / 3, avail.height() * 2 / 3);

        size = SkISize::Make(std::min(size.width(), avail.width()), std::max(1, std::min(size.height(), avail.height() - titlebar)));
        SkIPoint pos { prevRect.topLeft() };

        // Unknown (or not on this output): centered
        if (prevRect.isEmpty() || !SkIRect::Intersects(prevRect, avail))
            pos = SkIPoint::Make(avail.x() + (avail.width() - size.width()) / 2, avail.y() + (avail.height() - size.height() - titlebar) / 2);

        pos.fX = std::clamp(pos.x(), avail.x(), std::max(avail.x(), avail.right() - size.width()));
        pos.fY = std::clamp(pos.y(), avail.y(), std::max(avail.y(), avail.bottom() - size.height() - titlebar));
        prevRect = SkIRect::MakePtSize(pos, size);
    }

    if (animated)
        FullscreenAnimation::Begin(*this, false, exclusiveOutput() ? exclusiveOutput() : cursor()->output());

    // Back to maximized (if it was): with the title bar again.
    LToplevelRole::unsetFullscreenRequest();
    configureMaximizedSize();
    Workspaces::Sync(*this); // Back to the desktop
}

void ToplevelRole::restoredFromFullscreen() noexcept
{
    LSurface *surf { surface() };

    // Dragged meanwhile: where the user takes it
    if (!surf || isFullscreen() || isMaximized() || moveSession().isActive())
    {
        m_restoringFromFullscreen = false;
        return;
    }

    // The output it returns to: the one its previous rect is on (Louvre already cleared the
    // exclusive output; the cursor may be on another one)
    LOutput *output { nullptr };
    Int64 best { 0 };

    for (LOutput *o : compositor()->outputs())
    {
        SkIRect area;

        if (area.intersect(o->rect(), prevRect) && Int64(area.width()) * area.height() > best)
        {
            best = Int64(area.width()) * area.height();
            output = o;
        }
    }

    if (!output)
        output = cursor()->output();

    // Still at its fullscreen size (the state applied before its new size): at prevRect for now,
    // made reachable once it has the size asked for
    const SkISize size { windowGeometry().size() };

    if (output && size.width() >= output->size().width() && size.height() >= output->size().height() &&
        !(prevRect.width() >= output->size().width() && prevRect.height() >= output->size().height()))
    {
        surf->setPos(prevRect.topLeft());
        return;
    }

    m_restoringFromFullscreen = false;
    surf->setPos(prevRect.topLeft());

    // Its own size if it kept another one: reachable anyway
    if (output)
        keepReachable(output);
}

void ToplevelRole::fitIfYoung() noexcept
{
    static constexpr auto FitWindowMs { std::chrono::milliseconds(2000) };
    static constexpr UInt32 MaxFitAttempts { 3 }; // Some can't shrink (e.g. a large minimum size)

    if (decorationMode() != ServerSide || isMaximized() || isFullscreen() || resizeSession().isActive() ||
        m_fitAttempts >= MaxFitAttempts || std::chrono::steady_clock::now() - m_created > FitWindowMs)
        return;

    LOutput *output { cursor()->output() };

    if (!output)
        return;

    // The whole window (content + title bar) must fit the available area.
    const SkISize avail { output->availableGeometry().size() };
    const SkISize size { windowGeometry().size() };
    const SkISize fit { std::min(size.width(), avail.width()), std::min(size.height(), avail.height() - SSDTheme::TitlebarHeight) };

    if (size.isEmpty() || fit == size || fit.isEmpty())
        return;

    m_fitAttempts++;
    m_fitPending = true;
    configureSize(fit);
}

void ToplevelRole::unmaximizeInPlace() noexcept
{
    if (!isMaximized())
        return;

    // Where it is now: Louvre puts un-maximized windows back at prevRect (see stateChanged())
    prevRect = SkIRect::MakePtSize(surface()->pos(), windowGeometry().size());
    configureSize(windowGeometry().size());
    configureState(pendingConfiguration().windowState & ~CZWinMaximized);
}

void ToplevelRole::placeWithSize(SkIPoint pos, const SkISize &size, bool force) noexcept
{
    if (force || pendingConfiguration().size != size)
        configureSize(size);
    else if (serial() == pendingConfiguration().serial)
    {
        m_places.clear();
        surface()->setPos(pos);
        return;
    }

    // Several in the same configuration: the last one
    const UInt32 last { pendingConfiguration().serial };

    if (!m_places.empty() && m_places.back().serial == last)
        m_places.back().pos = pos;
    else
        m_places.push_back({ last, pos });
}

void ToplevelRole::reachPlace() noexcept
{
    std::optional<SkIPoint> pos;

    // The one that goes with the size it has now
    while (!m_places.empty() && m_places.front().serial <= serial())
    {
        pos = m_places.front().pos;
        m_places.pop_front();
    }

    if (pos && surface() && !moveSession().isActive() && !isMaximized() && !isFullscreen())
        surface()->setPos(*pos);
}

SkISize ToplevelRole::leastSize() const noexcept
{
    const SkISize ssd { SSD::MinSize() }, own { Tabs::MinSize(*this) };
    return { std::max(ssd.width(), own.width()), std::max(ssd.height(), own.height()) + pendingTitlebarHeight() };
}

void ToplevelRole::placeMapped() noexcept
{
    auto *surf { surface() };
    LOutput *output { exclusiveOutput() ? exclusiveOutput() : cursor()->output() };

    if (!surf || !output)
        return;

    const SkIRect avail { placeArea(output) };

    if (isFullscreen())
    {
        surf->setPos(output->pos());
        return;
    }

    // The surface position is the top-left of the whole window, title bar included (see rolePos()).
    if (isMaximized())
    {
        surf->setPos(avail.topLeft());
        return;
    }

    const SkISize size { windowGeometry().width(), windowGeometry().height() + titlebarHeight() };
    surf->setPos(avail.x() + (avail.width() - size.width()) / 2, avail.y() + (avail.height() - size.height()) / 2);

    if (surf->pos().y() < avail.y())
        surf->setY(avail.y());
}

void ToplevelRole::titleChanged()
{
    LToplevelRole::titleChanged();

    if (m_ssd)
        m_ssd->setTitle(title());

    Tiling::TitleChanged(*this);
    Tabs::Update(*this);
}

void ToplevelRole::updateDecorations() noexcept
{
    auto *surf { static_cast<Surface*>(surface()) };

    if (!surf)
        return;

    // Fullscreen ones keep them, even client-side decorated ones: the title bar is revealed with the
    // top bars (see TopbarAutoHide)
    const bool wanted { decorationMode() == ServerSide || isFullscreen() };

    if (wanted && !m_ssd)
        m_ssd = std::make_unique<SSD>(*this);
    else if (!wanted && m_ssd)
        m_ssd.reset();
    else if (m_ssd)
        m_ssd->update();

    // Square corners while fullscreen
    surf->view.setBottomRadius(m_ssd && !isFullscreen() ? SSDTheme::BorderRadius : 0);

    enforceMinSize();
    surf->view.syncPos();
}

void ToplevelRole::enforceMinSize() noexcept
{
    // Decorated windows smaller than the decorations allow (their shadow corners would overlap) are
    // asked to grow, once per undersized state (some can't, e.g. fixed size dialogs).
    const SkISize size { surface()->size() };
    const SkISize min { SSD::MinSize() };

    if (!m_ssd || size.isEmpty() || (size.width() >= min.width() && size.height() >= min.height()))
    {
        m_minSizeRequested = false;
        return;
    }

    if (m_minSizeRequested || isMaximized() || isFullscreen() || resizeSession().isActive())
        return;

    const SkISize wanted { std::max(size.width(), min.width()), std::max(size.height(), min.height()) };

    if ((maxSize().width() != 0 && maxSize().width() < wanted.width()) ||
        (maxSize().height() != 0 && maxSize().height() < wanted.height()))
        return;

    m_minSizeRequested = true;
    configureSize(wanted);
}

void ToplevelRole::minimizedChanged()
{
    // One of a group (e.g. from a shortcut of Louvre's): the group is minimized instead
    if (Tabs::MinimizedChanged(*this))
        return;

    // Like Louvre's default, but minimized windows stay activated: they're drawn as they were (e.g.
    // with their background blur) in their dock thumbnail. Restored without becoming the active
    // window (e.g. another window was activated meanwhile), they're deactivated then.
    if (isMinimized())
    {
        if (surface()->hasPointerFocus())
            seat()->pointer()->setFocus(nullptr);

        seat()->tablet()->clearFocus(surface());

        if (surface()->hasKeyboardFocus())
            seat()->keyboard()->setFocus(nullptr);

        moveSession().stop();
        resizeSession().stop();
    }
    else
    {
        // Restored: it's the active window again, above the others. If another one became the active
        // one meanwhile, it's told it was deactivated and activated again (sent as one
        // configuration): once acked it takes over like any other activation.
        // (Not a window parked behind its group's shown one, see Tabs)
        if (!Tabs::Parked(*this))
        {
            if (pendingConfiguration().windowState.has(CZWinActivated) && seat()->activeToplevel() != this)
                configureState(pendingConfiguration().windowState & ~CZWinActivated);

            configureState(pendingConfiguration().windowState | CZWinActivated);
            surface()->raise();
        }
    }

    auto *surf { static_cast<Surface*>(surface()) };

    // Not while Exposé is shown: right away (it rebuilds its layout)
    if (surf->mapped() && !Expose::Active() && !Tabs::Parked(*this))
        MinimizeAnimation::Start(*this, isMinimized());

    surf->view.syncVisibility();
    Workspaces::Sync(*this);
    Tiling::Check(*this); // Minimized: its tile goes to the others. Restored: it gets one again
    Expose::WindowsChanged();

    // Restored: the windows moved aside come back
    if (!isMinimized())
        ShowDesktop::WindowActivated(this);
    TopbarAutoHide::UpdateAll();
}

void ToplevelRole::appIdChanged()
{
    LToplevelRole::appIdChanged();

    // Keep the bar's view of the active app in sync (e.g. an app id set after activation).
    if (seat()->activeToplevel() == this)
        GetCompositor()->updateActiveHeavenClient();
}

void ToplevelRole::stateChanged(CZBitset<Changes> changes, const State &prev)
{
    LToplevelRole::stateChanged(changes, prev);

    // Maximized just before joining a group, applied after: Louvre raised it and put it at the top of the available area
    if (changes.has(StateChanged) && isMaximized() && !prev.windowState.has(CZWinMaximized) && exclusiveOutput() && Tabs::Grouped(*this))
    {
        surface()->setPos(placeArea(exclusiveOutput()).topLeft());
        Tabs::RaiseShown(*this);
    }

    updateDecorations();

    // (Un)fullscreened: its workspace, and the frame of its new size for the animation
    if (changes.has(StateChanged) && isFullscreen() != prev.windowState.has(CZWinFullscreen))
    {
        FullscreenAnimation::StateApplied(*this);
        Expose::WindowsChanged(); // Into/out of the desktop's layout
        static_cast<Surface*>(surface())->view.syncOpaqueRegion(); // Fully opaque while fullscreen

        // Out of fullscreen: back where it was (see restoredFromFullscreen())
        if (!isFullscreen())
        {
            m_restoringFromFullscreen = true;
            restoredFromFullscreen();
        }
        else
            m_restoringFromFullscreen = false;
    }
    else if (m_restoringFromFullscreen && changes.has(WindowGeometryChanged))
        restoredFromFullscreen();

    Workspaces::Sync(*this);

    // Resized along with another window: at the place that goes with its size
    reachPlace();

    // Tiled if it should be, and back in its tile once restored from maximized or fullscreen
    Tiling::Check(*this);

    if (changes.has(StateChanged) && (isFullscreen() != prev.windowState.has(CZWinFullscreen) || isMaximized() != prev.windowState.has(CZWinMaximized)))
    {
        Tiling::LayoutAll();
        Snapping::RoomLeft(); // Restored: whoever took a part of its half may be gone
    }

    Tabs::Update(*this); // Its group's bar follows its size and state

    // Activated in another workspace (e.g. from the dock): show it. Not mapped yet (Louvre applies
    // the state before mapping): once mapped and placed, see Surface::mappingChanged()
    if (changes.has(StateChanged) && isActivated() && !prev.windowState.has(CZWinActivated) && surface()->mapped())
        Workspaces::Reveal(*this);

    TopbarAutoHide::UpdateAll(); // (Un)fullscreened: hide/show the top bars of its output

    // Young windows that don't fit once decorated (see fitIfYoung()). Once refitted, centered again.
    if (changes.has(DecorationModeChanged | WindowGeometryChanged))
    {
        if (m_fitPending && changes.has(WindowGeometryChanged) && surface()->mapped())
        {
            m_fitPending = false;
            placeMapped();
        }

        fitIfYoung();
    }

    // Decorations shown/hidden while maximized: keep the window (now with or without its title bar)
    // at the top of the available area.
    if (changes.has(DecorationModeChanged) && isMaximized() && !isFullscreen() && exclusiveOutput())
        surface()->setPos(placeArea(exclusiveOutput()).topLeft());

    // Activated (new, clicked, or asked by e.g. the dock): it also gets the keyboard focus, which
    // apps (e.g. Qt ones) treat as being the active window.
    if (changes.has(StateChanged) && isActivated() && !prev.windowState.has(CZWinActivated))
    {
        auto *keyboard { seat()->keyboard() };

        // A window shown or brought forward (e.g. from the dock) while Launchpad is: it goes away
        ShellBus::HideLaunchpad();

        if (!keyboard->grab() && !surface()->hasKeyboardFocus() && !SessionLockManager::IsLocked())
            keyboard->setFocus(surface());
    }
}

void ToplevelRole::imageCaptureFrameRequest(LImageCaptureFrame *frame)
{
    // Like Louvre's default (the surface tree scaled to the buffer), plus the background blur behind
    // each surface (as last rendered on screen) and, for dock thumbnails (see CaptureManager), a
    // title bar.
    const bool thumbnail { CaptureManager::IsThumbnail(frame->session()) };
    auto target { frame->surface() };

    if (!target)
    {
        frame->fail(LImageCaptureFrame::Unknown);
        return;
    }

    const SkISize bufferSize { frame->session().bufferSize() };
    const SkRegion region { thumbnail ? SkRegion(SkIRect::MakeSize(bufferSize)) : frame->paintRegion() }; // Small: thumbnails are always redrawn whole

    if (region.isEmpty())
    {
        frame->ready();
        return;
    }

    // The window (title bar included for thumbnails) in logical units, scaled to the buffer
    SkISize window { windowGeometry().isEmpty() ? surface()->size() : windowGeometry().size() };
    const Int32 titlebar { thumbnail ? titlebarHeight() : 0 };
    window.fHeight += titlebar;

    const SkScalar sx { SkScalar(bufferSize.width()) / SkScalar(std::max(1, window.width())) };
    const SkScalar sy { SkScalar(bufferSize.height()) / SkScalar(std::max(1, window.height())) };

    auto pass { target->beginPass(RPassCap_Painter | RPassCap_SkCanvas) };

    if (!pass)
    {
        frame->fail(LImageCaptureFrame::Unknown);
        return;
    }

    // Transparent where nothing is drawn
    auto *painter { pass->getPainter() };
    painter->setBlendMode(RBlendMode::Src);
    painter->setColor(SK_ColorTRANSPARENT);
    painter->drawColor(region);

    // Title bar (light or dark, like the decorations), with its separator
    const Int32 barH { SkScalarRoundToInt(titlebar * sy) };

    if (barH > 0)
    {
        const CZColorScheme scheme { GetCompositor()->colorScheme() };
        painter->setColor(SSDTheme::TitlebarActive.resolve(scheme));
        painter->drawColor(SkRegion(SkIRect::MakeWH(bufferSize.width(), barH)));
        painter->setBlendMode(RBlendMode::SrcOver);
        painter->setColor(SSDTheme::Separator.resolve(scheme));
        painter->drawColor(SkRegion(SkIRect::MakeXYWH(0, barH - 1, bufferSize.width(), 1)));
    }

    painter->setBlendMode(RBlendMode::SrcOver);

    // Surface coordinates relative to the window geometry (below the title bar), to buffer pixels
    const SkIPoint origin { -windowGeometry().x(), -windowGeometry().y() + titlebar };

    const std::function<void(LSurface*, SkIPoint)> draw = [&](LSurface *s, SkIPoint pos)
    {
        // Its background blur, behind everything it shows
        if (auto *blur { static_cast<SurfaceBlurManager*>(s->backgroundBlur()) }; blur && blur->visible())
        {
            SkCanvas &c { *pass->getCanvas() };
            c.save();
            c.clipRegion(region);
            c.translate(pos.x() * sx, pos.y() * sy);
            c.scale(sx, sy);
            blur->fx.drawBlurred(c);
            c.restore();
            painter = pass->getPainter();
            painter->setBlendMode(RBlendMode::SrcOver);
        }

        for (auto *sub : s->subsurfacesBelow())
            if (sub->surface()->mapped())
                draw(sub->surface(), pos + sub->localPos());

        if (auto image { s->image() })
        {
            RDrawImageInfo info {};
            info.image = image;
            info.src = s->srcRect();
            info.srcScale = s->scale();
            info.srcTransform = s->bufferTransform();
            info.dst = SkIRect::MakeLTRB(
                SkScalarRoundToInt(pos.x() * sx),
                SkScalarRoundToInt(pos.y() * sy),
                SkScalarRoundToInt((pos.x() + s->size().width()) * sx),
                SkScalarRoundToInt((pos.y() + s->size().height()) * sy));
            info.minFilter = info.magFilter = RImageFilter::Linear;
            painter->drawImage(info, &region);
        }

        for (auto *sub : s->subsurfacesAbove())
            if (sub->surface()->mapped())
                draw(sub->surface(), pos + sub->localPos());
    };

    draw(surface(), origin);
    pass.reset();
    frame->ready();
}
