#include <Louvre/Seat/LTextInput.h>
#include <Louvre/Roles/LInputPopupRole.h>
#include <Core/AccessibilitySettings.h>
#include <Core/SleepLock.h>
#include <Roles/ToplevelRole.h>
#include <Louvre/Roles/LBaseSurfaceRole.h>
#include <Core/CZCore.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/LCompositor.h>
#include <Ream/RSurface.h>
#include <Ream/RPass.h>
#include <Seat/Output.h>
#include <Core/DisplaySettings.h>
#include <Louvre/Seat/LSeat.h>
#include <Seat/Pointer.h>
#include <Roles/Surface.h>
#include <Effects/SurfaceBlurManager.h>
#include <Core/CaptureManager.h>
#include <Capture/CaptureRequest.h>
#include <Scene/Scene.h>
#include <Scene/SurfaceView.h>
#include <Louvre/Roles/LLayerRole.h>
#include <Effects/MinimizeAnimation.h>
#include <Effects/FullscreenAnimation.h>
#include <Core/Workspaces.h>
#include <Core/Tiling.h>
#include <Core/SessionState.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Effects/TopbarAutoHide.h>
#include <Effects/Zoom.h>
#include <Core/SessionLock.h>
#include <Capture/Screenshot.h>
#include <Capture/ScreenRecorder.h>
#include <Core/CZLinearAnimation.h>
#include <Core/CZEase.h>
#include <Core/Log.h>
#include <AK/Nodes/AKRenderable.h>
#include <functional>
#include <cxxabi.h>
#include <typeinfo>

Output::Resources::Resources(Output &output) noexcept : output(output)
{
    auto *scene { GetScene() };

    target = scene->scene->makeTarget();
    target->setClearColor(SK_ColorBLACK);
    target->userData = &output;

    target->onMarkedDirty.subscribe(this, [this](auto &){
        if (!ignoreKayRepaintCalls)
            this->output.repaint();
    });
}

void Output::initializeGL()
{
    CaptureRequest::OutputsChanged();
    res = std::make_unique<Resources>(*this);
    blackout = std::make_unique<ResizeBlackout>(*this);
    initLayers();
    m_lastRect = rect();
    DisplaySettings::Apply(this); // Oversampling

    // Enabled by an output configuration: black with the others until its desktop appears
    if (ResizeBlackout::GroupActive())
        blackout->joinGroup();
}

void Output::paintGL()
{
    /* The session is being left, or is coming back (see SessionState): the outputs are being
     * removed, or were just plugged again and nothing is back in place yet. Their threads still
     * get to paint meanwhile (the backend suspends and resumes without the compositor's lock):
     * nothing is laid out or drawn until everything is restored (they're repainted then). */
    if (SessionState::Suspended())
        return;

    auto core { CZCore::Get() };
    core->updateAnimations();

    // Its shell caught up with a new size: the black fades out
    blackout->update();

    // Content of outputs switching workspaces is only drawn on them
    Workspaces::BeginRender(this);

    syncVSync();

    res->ignoreKayRepaintCalls = true;
    syncSurfaceViews();
    TopbarAutoHide::SyncMirrors(this);
    res->ignoreKayRepaintCalls = false;

    // Bake (un)minimizing toplevels (needs this thread's GL context) before rendering.
    MinimizeAnimation::ProcessPending(*this);

    // Exposé / fullscreen animations: snapshots of the windows that drew
    Expose::ProcessPending(*this);
    ShowDesktop::ProcessPending(*this);
    FullscreenAnimation::ProcessPending();

    // Zoomed (see Zoom): only part of it is rendered, magnified to the whole screen. Before the
    // cursor is placed (Louvre paints it there, magnified)
    const SkIRect viewport { Zoom::Viewport(*this) };
    const bool zoomed { !zoomRect().isEmpty() };

    // Before laying out the scene: it may be presented directly (see scanoutCandidate()), not zoomed
    updateScanoutFeedback();
    const bool onlyNewDamage { AccessibilitySettings::OnlyNewDamage() };
    Surface *scanoutSurface { zoomed || onlyNewDamage ? nullptr : scanoutCandidate() };

    auto surface { RSurface::WrapImage(image()) };
    surface->setGeometry({
        .viewport = SkRect::Make(viewport),
        .dst = SkRect::Make(image()->size()),
        .transform = transform()
    });

    auto target { res->target };
    target->surface = surface;
    target->age = imageAge();

    /* Debugging (see AccessibilitySettings): over black, only what changed since the previous frame
     * (age 1: not also what this image missed). Once turned off, the images have nothing else: the
     * whole screen is repainted. */
    if (onlyNewDamage)
    {
        target->age = 1;

        if (auto pass { surface->beginPass(RPassCap_Painter) })
        {
            pass->getPainter()->setColor(SK_ColorBLACK);
            pass->getPainter()->clear();
        }
    }
    else if (m_onlyNewDamage)
        target->age = 0;

    m_onlyNewDamage = onlyNewDamage;

    // Transformed (rotated, flipped): the previous frames' content (and their damage) is laid out
    // differently, the whole screen is repainted
    if (transform() != m_lastTransform)
    {
        m_lastTransform = transform();
        target->age = 0;
    }

    // Oversampling toggled (see DisplaySettings): what the screen images already have was rendered the
    // other way (scaled down or not), the whole screen is repainted
    if (const bool oversampling { usingFractionalScale() && oversamplingEnabled() }; oversampling != m_lastOversampling)
    {
        m_lastOversampling = oversampling;
        target->age = 0;
    }

    target->setBakedNodesScale(scale());
    target->outDamage = &damage;

    // Another part shown (zoomed, see Zoom): the previous frames' content is somewhere else
    if (viewport != m_lastViewport)
    {
        m_lastViewport = viewport;
        target->age = 0;
    }

    // Zoomed: the target's coordinates are the viewport's, the screen's are magnified
    const SkScalar zoomX { SkScalar(rect().width()) / SkScalar(viewport.width()) };
    const SkScalar zoomY { SkScalar(rect().height()) / SkScalar(viewport.height()) };
    const auto mapRegion = [](const SkRegion &region, SkScalar sx, SkScalar sy) {
        SkRegion mapped;

        for (SkRegion::Iterator it(region); !it.done(); it.next())
        {
            const SkIRect &r { it.rect() };
            mapped.op(SkRect::MakeLTRB(r.left() * sx, r.top() * sy, r.right() * sx, r.bottom() * sy).roundOut(), SkRegion::kUnion_Op);
        }

        return mapped;
    };

    // Without a cursor plane Louvre paints the cursor on top: what was under it must be repainted
    // (empty while oversampling, Louvre restores it then).
    const SkRegion zoomedCursorDamage { zoomed ? mapRegion(softwareCursorDamage(), 1.f / zoomX, 1.f / zoomY) : SkRegion() };
    target->inDamage = zoomed ? &zoomedCursorDamage : &softwareCursorDamage();

    /* A fullscreen window that may be presented directly: the scene is only laid out (empty clip,
     * nothing is drawn), to check nothing visible is on top of it. If it can't be, the frame is
     * painted for real, entirely (the layout pass consumed the damage). */
    const SkRegion layoutOnly;
    bool scannedOut { false };

    if (scanoutSurface)
        target->inClip = &layoutOnly;

    GetScene()->scene->render(target);
    target->inClip = nullptr;

    if (scanoutSurface)
    {
        std::string coveredReason;
        const bool uncovered { nothingAbove(*scanoutSurface, &coveredReason) };

        if (ScanoutDryRun())
        {
            // Logged on changes, the frame is painted (no cooldown: each change is seen)
            const LScanoutResult result { uncovered ? LScanoutResult::Ok : LScanoutResult::Unsupported };

            const std::string message { uncovered ? "would be on" : coveredReason };

            if (message != m_lastScanoutMessage || !m_scanoutTried)
            {
                Log(CZDebug, "[{}] Direct scanout (dry run): {}", name(), message);
                m_lastScanoutMessage = message;
                m_lastScanoutResult = result;
                m_scanoutTried = true;
            }

            target->age = 0;
            GetScene()->scene->render(target);
        }
        else
        {
            const auto result { uncovered ? scanout(scanoutSurface) : LScanoutResult::Unsupported };
            scannedOut = result == LScanoutResult::Ok;

            const std::string message { scannedOut ? "on" : uncovered ? std::string(LScanoutResultString(result)) : coveredReason };

            if (message != m_lastScanoutMessage || !m_scanoutTried)
            {
                Log(CZDebug, "[{}] Direct scanout: {}", name(), message);
                m_lastScanoutMessage = message;
                m_lastScanoutResult = result;
                m_scanoutTried = true;
            }

            if (scannedOut)
                m_scanoutFailures = 0;
            else
            {
                // Covered (e.g. by a HUD): tried again soon. Refused by the backend: probably again
                // the next time, so retried less often
                m_scanoutCooldown = ScanoutCooldownFrames;

                if (uncovered)
                {
                    m_scanoutCooldown <<= std::min(m_scanoutFailures, ScanoutMaxBackoff);
                    m_scanoutFailures++;
                }

                target->age = 0;
                GetScene()->scene->render(target);
            }
        }
    }
    else if (m_scanoutTried && m_lastScanoutResult == LScanoutResult::Ok)
    {
        Log(CZDebug, "[{}] Direct scanout: off", name());
        m_lastScanoutResult = LScanoutResult::Unsupported;
        m_lastScanoutMessage = "off";
    }

    // What changed, in screen coordinates
    if (zoomed)
    {
        damage = mapRegion(damage, zoomX, zoomY);
        damage.op(SkIRect::MakeSize(size()), SkRegion::kIntersect_Op);
    }

    const bool changed { !damage.isEmpty() };

    // Cleared: everything outside of the damage changed too
    if (onlyNewDamage)
        damage.setRect(SkIRect::MakeSize(size()));

    Workspaces::EndRender();

    // Requested (see Screenshot::Take()), or recorded (see ScreenRecorder): this frame as shown,
    // without the cursor (never scanned out then)
    if (!scannedOut)
    {
        Screenshot::Capture(*this);
        ScreenRecorder::Capture(*this);
    }

    handleSurfaceCallbacks();
    updateCapturedBlurs();

    /* Animations advance with frames (see Crystals::initialized()). Keep repainting only while
     * they're actually running (animationCount() also counts stopped-but-still-registered ones,
     * which would busy-loop repaints forever), and only where they show: an output whose frame
     * changed nothing stops, and is repainted again when a step changes something on it (Kay marks
     * its target dirty, see Resources). One output always goes on, so they keep advancing even if a
     * step changes nothing anywhere (e.g. less than a pixel).
     * Exposé's hidden windows get their frame callbacks when they draw (see Expose::SurfaceDamaged())
     * and at its heartbeat. */
    if (core->hasRunningAnimations() && (changed || compositor()->outputs().empty() || compositor()->outputs().front() == this))
        repaint();

    // Animations that ended may have left something else under the still cursor
    static_cast<Pointer*>(seat()->pointer())->outputPainted();

    // Locking before sleeping: the computer sleeps once every output drew a locked frame
    SleepLock::OutputPainted(this);
}

void Output::moveGL()
{
    CaptureRequest::OutputsChanged();
    updateLayers();
    repaint();
    m_lastRect = rect();
    Workspaces::ScheduleReachable();
}

void Output::resizeGL()
{
    CaptureRequest::OutputsChanged();
    Workspaces::ScheduleReachable();

    // Resized (e.g. rotated, another mode): the outputs right of / below it keep touching it, so
    // none overlaps it (input would go to the wrong one) or leaves a gap (the cursor couldn't cross)
    const SkIRect prev { m_lastRect };
    const SkIRect now { rect() };
    m_lastRect = now;

    // A new size: black until the desktop, the docks and the top bars committed theirs
    if (!prev.isEmpty() && prev.size() != now.size())
        blackout->begin();

    if (!Configuring && !prev.isEmpty() && prev.topLeft() == now.topLeft() && prev.size() != now.size())
    {
        // Their windows move with them
        const auto placements { Workspaces::Placements() };

        const Int32 dw { now.width() - prev.width() };
        const Int32 dh { now.height() - prev.height() };

        for (LOutput *o : compositor()->outputs())
        {
            if (o == this)
                continue;

            SkIPoint pos { o->pos() };

            if (pos.x() >= prev.right())
                pos.fX += dw;
            else if (pos.y() >= prev.bottom())
                pos.fY += dh;

            if (pos != o->pos())
                o->setPos(pos);
        }

        // Back inside an output if it's not anymore
        cursor()->setPos(cursor()->pos());
        Workspaces::FollowOutputs(placements);
    }

    updateLayers();
    repaint();
}

void Output::SyncLastRects() noexcept
{
    for (LOutput *o : compositor()->outputs())
        static_cast<Output*>(o)->m_lastRect = o->rect();
}

void Output::availableGeometryChanged()
{
    // Once settled too (see Workspaces::EnsureReachable())
    Workspaces::ScheduleReachable();
    Tiling::LayoutAll(); // The tiles share the new area

    // Applying an output configuration: once done (outputs may still move)
    if (Configuring)
        return;

    // Rotated, resized, a panel appeared/went away: its windows (any workspace's) stay inside it
    for (Surface *surface : GetSurfaces())
    {
        auto *toplevel { static_cast<ToplevelRole*>(surface->toplevel()) };

        if (!toplevel || !surface->mapped())
            continue;

        Workspaces *ws { Workspaces::Find(surface) };

        if ((ws && static_cast<LOutput*>(&ws->output()) == this) || toplevel->exclusiveOutput() == this)
            toplevel->keepReachable(this);
    }
}

void Output::uninitializeGL()
{
    CaptureRequest::OutputsChanged();
    ScreenRecorder::OutputRemoved(*this);
    blackout.reset();
    res.reset();
}

void Output::initLayers() noexcept
{
    for (int i = 0; i < LLayerOverlay + 1; i++)
    {
        res->layers[i].setPassive(); // Structure only (see Scene)
        res->layers[i].layout().setPositionType(YGPositionTypeAbsolute);
        res->layers[i].layout().setAlignItems(YGAlignCenter);
        res->layers[i].layout().setJustifyContent(YGJustifyCenter);
        res->layers[i].setParent(&GetScene()->layers[i]);
    }

    updateLayers();
}

void Output::updateLayers() noexcept
{
    for (int i = 0; i < LLayerOverlay + 1; i++)
    {
        res->layers[i].layout().setPosition(YGEdgeLeft, pos().x());
        res->layers[i].layout().setPosition(YGEdgeTop, pos().y());
        res->layers[i].layout().setWidth(rect().width());
        res->layers[i].layout().setHeight(rect().height());
    }

    // Else a fullscreen workspace's black one stays where this output was, over another one's desktop
    if (workspaces)
        workspaces->placeBackdrops();
}

void Output::syncVSync() noexcept
{
    bool vsync { true };

    if (canDisableVSync() && workspaces && !workspaces->moving() && !SessionLockManager::IsLocked() &&
        !Expose::Active() && !ShowDesktop::Active() && zoomRect().isEmpty())
    {
        if (ToplevelRole *toplevel { workspaces->currentFullscreen() })
        {
            LSurface *surface { toplevel->surface() };
            vsync = !surface || !surface->mapped() || surface->prefersVSync() ||
                    FullscreenAnimation::HidesSurface(surface) || FullscreenAnimation::WantsFrames(surface);
        }
    }

    if (vsync != isVSyncEnabled() && enableVSync(vsync))
        Log(CZDebug, "[{}] V-sync {}", name(), vsync ? "on" : "off (asked by the fullscreen window)");
}

void Output::syncSurfaceViews() noexcept
{
    // Their window may have moved
    if (seat()->textInput())
        for (LInputPopupRole *popup : seat()->textInput()->popups())
            popup->update();

    const Workspaces::FindCache findCache; // Nothing changes meanwhile

    for (Surface *surface : GetSurfaces())
    {
        surface->view.syncVisibility();

        if (!surface->view.visible())
            continue;

        surface->view.syncPos();
    }
}

void Output::updateCapturedBlurs() noexcept
{
    // The blur behind a window is part of its captures (see ToplevelRole::imageCaptureFrameRequest())
    for (Surface *surface : GetSurfaces())
    {
        auto *blur { static_cast<SurfaceBlurManager*>(surface->backgroundBlur()) };

        if (!blur->blurred)
            continue;

        blur->blurred = false;

        LSurface *root { surface };

        while (root->subsurface() && root->parent())
            root = root->parent();

        if (root->toplevel())
            CaptureManager::ToplevelChanged(*root->toplevel());
    }
}

void Output::handleSurfaceCallbacks() noexcept
{
    const Workspaces::FindCache findCache; // Nothing changes meanwhile

    for (Surface *surface : GetSurfaces())
    {
        // A commit without new damage (e.g. a layout change that renders the same pixels) doesn't
        // repaint the view, so it's never "rendered": answer its frame callbacks anyway, otherwise
        // the client waits for them forever and stops updating (e.g. a dock animation stalling).
        const bool idleCommit { !surface->hasDamage() && surface->view.visible() && !surface->view.intersectedTargets().empty() };

        // Drawn by a fullscreen animation: it keeps drawing (its new size is awaited)
        if (surface->view.view.renderedOnLastTarget() || idleCommit || surface->cursorRole() ||
            FullscreenAnimation::WantsFrames(surface) || Expose::WantsFrames(surface) || ShowDesktop::WantsFrames(surface))
        {
            surface->view.view.clearRenderedOnLastTarget();
            surface->requestNextFrame();
        }

        // Hidden top bars (see TopbarAutoHide) stay on their output (e.g. keeping their scale)
        // Hidden while the session is locked: they stay on their outputs too
        if (TopbarAutoHide::HidesSurface(surface) || Workspaces::IsParked(surface) || FullscreenAnimation::HidesSurface(surface) ||
            Expose::HidesSurface(surface) || ShowDesktop::HidesSurface(surface) || (SessionLockManager::IsLocked() && !SessionLockManager::IsLockClientSurface(surface)))
            continue;

        // Not mapped (e.g. a window waiting for its first buffer, or shown again): it stays on the
        // output its first configure gave it (see ToplevelRole::configureRequest()), so its first
        // buffer has that output's scale. Its view may still intersect where it was before.
        if (!surface->mapped())
            continue;

        bool outputFound;

        for (LOutput *output : compositor()->outputs())
        {
            outputFound = false;

            for (auto *target : surface->view.intersectedTargets())
            {
                if (target->userData == output)
                {
                    outputFound = true;
                    break;
                }
            }

            if (outputFound)
                surface->sendOutputEnterEvent(output);
            else
                surface->sendOutputLeaveEvent(output);
        }
    }
}

Surface *Output::scanoutCandidate() noexcept
{
    // Failed recently: not retried every frame (each failure costs a full repaint)
    if (m_scanoutCooldown > 0)
    {
        m_scanoutCooldown--;
        return nullptr;
    }

    // A fullscreen workspace shown, settled, with nothing moving or fading anywhere
    auto *ws { workspaces.get() };
    ToplevelRole *toplevel { ws ? ws->currentFullscreen() : nullptr };

    // Not a fullscreen workspace: nothing to log
    if (!toplevel)
    {
        logScanoutBlocker("");
        return nullptr;
    }

    if (ws->moving() || ws->closing(ws->current()))
    {
        logScanoutBlocker("the workspace is sliding");
        return nullptr;
    }

    if (!toplevel->surface() || !toplevel->surface()->mapped())
    {
        logScanoutBlocker("the fullscreen window isn't mapped");
        return nullptr;
    }

    if (CZCore::Get()->hasRunningAnimations())
    {
        // Which ones (type, value), to find animations that never stop
        std::string running;

        for (CZAnimation *a : CZCore::Get()->animations())
        {
            if (!a->isRunning())
                continue;

            int status { 0 };
            char *name { abi::__cxa_demangle(typeid(*a).name(), nullptr, nullptr, &status) };
            running += std::format("{}{} {:p}", running.empty() ? "" : ", ", status == 0 && name ? name : typeid(*a).name(), (void*)a);
            free(name);
        }

        logScanoutBlocker(std::format("an animation is running ({})", running));
        return nullptr;
    }

    if (Expose::Active() || ShowDesktop::Active())
    {
        logScanoutBlocker("Exposé or Show Desktop is active");
        return nullptr;
    }

    if (SessionLockManager::IsLocked())
    {
        logScanoutBlocker("the session is locked");
        return nullptr;
    }

    if (Screenshot::Pending(*this))
    {
        logScanoutBlocker("a screenshot is pending");
        return nullptr;
    }

    if (ScreenRecorder::Pending(*this))
    {
        logScanoutBlocker("it's being recorded");
        return nullptr;
    }

    // What Louvre checks (buffer type, size, cursor, captures...). Unsupported is checked last: in a
    // dry run everything else passed.
    if (const auto result { checkScanout(toplevel->surface()) };
        result != LScanoutResult::Ok && !(ScanoutDryRun() && result == LScanoutResult::Unsupported))
    {
        const auto *s { toplevel->surface() };
        logScanoutBlocker(std::format("Louvre: {} (surface {}x{}, output {}x{}, buffer {}, {} subsurface(s))",
            LScanoutResultString(result), s->size().width(), s->size().height(), size().width(), size().height(),
            s->bufferResource() ? "attached" : "none", s->subsurfacesBelow().size() + s->subsurfacesAbove().size()));
        return nullptr;
    }

    logScanoutBlocker("");
    return static_cast<Surface*>(toplevel->surface());
}

bool Output::ScanoutDryRun() noexcept
{
    static const bool dryRun { [] { const char *env { getenv("CZ_CRYSTALS_SCANOUT_DRY_RUN") }; return env && atoi(env) == 1; }() };
    return dryRun;
}

void Output::logScanoutBlocker(std::string_view reason) noexcept
{
    if (m_scanoutBlocker == reason)
        return;

    m_scanoutBlocker = reason;

    if (!reason.empty())
        m_lastScanoutMessage.clear();

    if (!reason.empty())
        Log(CZDebug, "[{}] Direct scanout: not tried, {}", name(), reason);
}

static std::string NodeString(AKNode *node) noexcept
{
    const auto r { node->worldRect() };
    int status { 0 };
    char *name { abi::__cxa_demangle(typeid(*node).name(), nullptr, nullptr, &status) };
    std::string str { std::format("{} ({},{} {}x{})", status == 0 && name ? name : typeid(*node).name(), r.x(), r.y(), r.width(), r.height()) };
    free(name);
    return str;
}

// Whether @p node belongs to a layer surface (a shell panel) that doesn't count over @p output:
// - It belongs to another output: e.g. a neighbor's dock, whose shadow margin crosses the edge.
// - It only draws a thin strip (@p drawn) along one of the output's edges (auto-hidden: the strip
//   left to reveal it with the pointer).
static bool IsIgnoredPanel(AKNode *node, const SkIRect &drawn, const SkIRect &out, const LOutput *output) noexcept
{
    SurfaceView *view { nullptr };

    for (AKNode *n { node }; n && !view; n = n->parent())
        view = dynamic_cast<SurfaceView*>(n);

    if (!view || !view->surface.layerRole())
        return false;

    if (auto *panelOutput { view->surface.layerRole()->exclusiveOutput() }; panelOutput && panelOutput != output)
        return true;

    constexpr Int32 t { Output::ScanoutPanelEdgeTolerance };
    const bool horizontal { drawn.height() <= t && (drawn.top() == out.top() || drawn.bottom() == out.bottom()) };
    const bool vertical { drawn.width() <= t && (drawn.left() == out.left() || drawn.right() == out.right()) };
    return horizontal || vertical;
}

bool Output::nothingAbove(Surface &surface, std::string *reason) const noexcept
{
    const SkIRect out { rect() };
    AKNode *content { &surface.view.view };

    // Drawn exactly over the output, fully opaque (laid out by the render() that preceded)
    if (!content->visible() || content->worldRect() != out)
    {
        if (reason)
            *reason = std::format("the window's content {} isn't drawn exactly over the output ({},{} {}x{}){}",
                NodeString(content), out.x(), out.y(), out.width(), out.height(), content->visible() ? "" : " (hidden)");
        return false;
    }

    if (auto *renderable { content->asRenderable() }; !renderable || renderable->opacity() < 1.f)
    {
        if (reason)
            *reason = "the window's content is translucent";
        return false;
    }

    // In paint order: nothing visible drawn after the content may touch the output (title bars,
    // subsurfaces, popups, top bars, HUDs, blackouts...). What's drawn before is covered by it.
    bool found { false };
    bool blocked { false };

    const std::function<void(AKNode*)> visit = [&](AKNode *node)
    {
        if (blocked || !node->visible())
            return;

        if (node == content)
        {
            found = true;
            return;
        }

        if (found)
        {
            // What it draws over the output: its rect minus what it doesn't draw (its invisible region,
            // e.g. a hidden dock's transparent strip kept on screen to reveal it with the pointer)
            bool drawsOverOutput { false };
            SkIRect drawnBounds {};
            auto *renderable { node->asRenderable() };

            if (renderable && renderable->opacity() > 0.f && SkIRect::Intersects(node->worldRect(), out))
            {
                SkRegion drawn { node->worldRect() };
                drawn.op(out, SkRegion::kIntersect_Op);

                if (!renderable->invisibleRegion.isEmpty())
                {
                    SkRegion invisible { renderable->invisibleRegion };
                    invisible.translate(node->worldRect().x(), node->worldRect().y());
                    drawn.op(invisible, SkRegion::kDifference_Op);
                }

                drawsOverOutput = !drawn.isEmpty();
                drawnBounds = drawn.getBounds();

                // A shell panel's auto-hidden edge strip (e.g. the dock's few points left on screen to
                // reveal it with the pointer): ignored if thin and along one of the output's edges
                if (drawsOverOutput && IsIgnoredPanel(node, drawnBounds, out, this))
                    drawsOverOutput = false;
            }

            if (drawsOverOutput)
            {
                blocked = true;

                if (reason)
                {
                    const auto inv { renderable->invisibleRegion.getBounds() };
                    *reason = std::format("drawn on top (output {},{} {}x{}, invisible region bounds {},{} {}x{}, drawn over the output {},{} {}x{}): {}",
                        out.x(), out.y(), out.width(), out.height(), inv.x(), inv.y(), inv.width(), inv.height(),
                        drawnBounds.x(), drawnBounds.y(), drawnBounds.width(), drawnBounds.height(), NodeString(node));

                    for (AKNode *parent { node->parent() }, *n { node }; parent && n != GetScene()->scene->root(); n = parent, parent = parent->parent())
                        *reason += std::format(" < {}", NodeString(parent));
                }
                return;
            }
        }

        for (auto *child : node->children())
            visit(child);
    };

    visit(GetScene()->scene->root());

    if (!found && reason)
        *reason = "the window's content isn't in the scene (or an ancestor is hidden)";

    return found && !blocked;
}

void Output::updateScanoutFeedback() noexcept
{
    LSurface *fullscreen { nullptr };

    if (workspaces)
        if (auto *toplevel { workspaces->currentFullscreen() })
            fullscreen = toplevel->surface();

    if (m_scanoutFeedbackSurface == fullscreen)
        return;

    m_scanoutFailures = 0; // Another window: tried anew

    // No longer fullscreen here: back to the default feedback (unless another output took it)
    if (auto *prev { m_scanoutFeedbackSurface.get() }; prev && prev->scanoutFeedbackOutput() == this)
        prev->setScanoutFeedbackOutput(nullptr);

    m_scanoutFeedbackSurface.reset(fullscreen);

    if (fullscreen)
        fullscreen->setScanoutFeedbackOutput(this);
}
