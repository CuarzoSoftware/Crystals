#include <cstring>
#include <CZ/Core/Events/CZColorSchemeEvent.h>
#include <Core/Volume.h>
#include <Louvre/Protocols/BackgroundBlur/GBackgroundBlurManager.h>
#include <Louvre/Protocols/InvisibleRegion/GInvisibleRegionManager.h>
#include <Louvre/Protocols/SvgPath/GSvgPathManager.h>
#include <Louvre/Protocols/AppMenu/GAppMenuManager.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Cursor/LCursorSource.h>
#include <Louvre/LGlobal.h>
#include <Core/CZCursorShape.h>
#include <Core/Client.h>
#include <Louvre/Roles/LLayerRole.h>
#include <Louvre/Roles/LSurface.h>
#include <Core/Crystals.h>
#include <Core/CaptureManager.h>
#include <Core/Log.h>
#include <Scene/Scene.h>
#include <Effects/TopbarAutoHide.h>

#include <Roles/Surface.h>
#include <Roles/SubsurfaceRole.h>
#include <Roles/ToplevelRole.h>
#include <Roles/PopupRole.h>
#include <Roles/InputPopupRole.h>
#include <Seat/TextInput.h>
#include <Roles/LayerRole.h>
#include <Decorations/SSDTheme.h>
#include <Decorations/SSD.h>

#include <Seat/Seat.h>
#include <Seat/Output.h>
#include <Seat/Pointer.h>
#include <Seat/Tablet.h>
#include <Seat/Touch.h>
#include <Seat/DND.h>
#include <Effects/DNDReturnAnimation.h>
#include <Seat/Keyboard.h>
#include <Core/SessionLock.h>
#include <Core/SleepLock.h>

#include <Effects/SurfaceBlurManager.h>
#include <Effects/MinimizeAnimation.h>
#include <Effects/OpenFromIcon.h>
#include <Effects/FullscreenAnimation.h>
#include <Core/OutputConfig.h>
#include <Core/Workspaces.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Core/SoundSettings.h>
#include <Core/Attention.h>
#include <Core/ShellBus.h>
#include <Core/KeyboardSettings.h>
#include <Core/TrackpadSettings.h>
#include <Core/MouseSettings.h>
#include <Core/TabletSettings.h>
#include <Core/Snapping.h>
#include <Core/Tabs.h>
#include <Core/Tiling.h>
#include <Core/AccessibilitySettings.h>
#include <Core/DisplaySettings.h>
#include <Capture/MainQueue.h>
#include <Capture/CaptureBus.h>
#include <Capture/CaptureUI.h>
#include <Capture/CaptureRequest.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/ScreenRecorder.h>

#include <CZ/Ream/RResourceTracker.h>

Crystals::Crystals() noexcept
{
    LBackgroundBlur::MaskCaps.set(LBackgroundBlur::RoundRectMaskCap | LBackgroundBlur::SVGPathMaskCap);
}

void Crystals::initialized() noexcept
{
    // Animations advance only with frames (Output::paintGL()), no timer: everything animated here
    // repaints, so frames keep coming while they run. Without frames (screens off, another VT) they
    // wait, and jump to where they should be on the next one.
    auto core { CZCore::Get() };
    core->setAnimationInterval(0);

    // Kay's theme assets (window shadows, corners and buttons of SSD windows) through the
    // AssetBroker: the same images apps use. Requests to the service are synchronous, but only made
    // for assets not loaded yet (a few per scale, see SSD::WarmUp()); drawn here if it doesn't answer.
    // Whether this session shares them (Settings tells when logging out is needed to apply a change)
    ABCore::RecordSessionEnabled();
    assetBroker = ABCore::GetOrMake(ABMode::Auto);

    MainQueue::Init();
    app = AKApp::GetOrMake();
    scene = Scene::Make();
    initColorScheme();
    SSD::WarmUp(); // Not when the first decorated window appears (the font lookup stalls)
    TrackpadSettings::Init();
    MouseSettings::Init();
    TabletSettings::Init();
    Tiling::Init();
    Snapping::Init();
    AccessibilitySettings::Init();
    GetSeat()->configureInputDevices();
    // Like LCompositor::initialized(), but the outputs as saved (see OutputConfig)
    loadCursorShapes();
    OutputConfig::InitializeOutputs();
    DisplaySettings::Init(); // Oversampling (the outputs initialized later get it in Output::initializeGL())
    SoundSettings::PlayStartup();
    ShellBus::Init();
    CaptureManager::Init(); // Before any client
    CaptureBus::Init(); // Screenshots (cz-screencapture), on ShellBus' connection
    KeyboardSettings::Init();
    SleepLock::Init();          // Locks the session when the computer sleeps (System Settings › Lock Screen)

    if ((heaven = HNCompositor::GetOrMake()))
    {
        heaven->onClientRegistered.subscribe(this, [this](const char *privateHandle, const char *dbusId){
            for (auto *cli : clients())
            {
                if (strcmp(cli->privateHandle().c_str(), privateHandle) == 0)
                {
                    Log(CZInfo, CZLN, "Found LClient for D-BUS ID {}", dbusId);
                    cli->dbusId = dbusId;

                    // Its menus may be the ones to show now (its toplevel's, a dialog's shown for it,
                    // or the desktop's)...
                    updateActiveHeavenClient();

                    // ...or it was just launched and has no window yet (see appIdOwned())
                    for (const std::string &appId : ShellBus::NamesOwnedBy(dbusId))
                        appIdOwned(appId);
                    return;
                }
            }
        });

        heaven->onBarProtocolsChanged.subscribe(this, [this](){ updateAppMenuGlobal(); });
        updateAppMenuGlobal();

        heaven->onCloseActiveClient.subscribe(this, [this](){
            if (seat()->activeToplevel())
                seat()->activeToplevel()->close();
        });

        heaven->onToggleActiveClientFullscreen.subscribe(this, [this](){
            if (auto *tl = seat()->activeToplevel())
            {
                auto state { tl->pendingConfiguration().windowState };
                if (state.has(CZWinFullscreen))
                    tl->unsetFullscreenRequest();
                else
                    tl->setFullscreenRequest(nullptr);
            }
        });

        heaven->onToggleActiveClientMaximized.subscribe(this, [this](){
            if (auto *tl = seat()->activeToplevel())
            {
                auto state { tl->pendingConfiguration().windowState };
                if (state.has(CZWinMaximized))
                    tl->unsetMaximizedRequest();
                else
                    tl->setMaximizedRequest();
            }
        });

        heaven->onToggleActiveClientMinimized.subscribe(this, [this](){
            if (auto *tl = static_cast<ToplevelRole*>(seat()->activeToplevel()))
            {
                // Through the requests: rejected while fullscreen, and for its group if it's in one
                // (see ToplevelRole)
                if (tl->putAway())
                    tl->unsetMinimizedRequest();
                else
                    tl->setMinimizedRequest();
            }
        });
    }
}

bool Crystals::IsDesk(LSurface *surface) noexcept
{
    if (!surface)
        return false;

    if (surface->parent())
        surface = surface->topmostParent();

    return surface->layerRole() && surface->layerRole()->scope() == DeskScope;
}

bool Crystals::IsShell(LSurface *surface) noexcept
{
    if (!surface)
        return false;

    if (surface->parent())
        surface = surface->topmostParent();

    if (!surface->layerRole())
        return false;

    for (const char *scope : ShellScopes)
        if (surface->layerRole()->scope() == scope)
            return true;

    return false;
}

bool Crystals::IsLaunchpad(LSurface *surface) noexcept
{
    if (!surface)
        return false;

    if (surface->parent())
        surface = surface->topmostParent();

    return surface->layerRole() && surface->layerRole()->scope() == LaunchpadScope;
}

bool Crystals::IsShellClient(const LClient *client) noexcept
{
    if (!client)
        return false;

    for (LSurface *s : compositor()->surfaces())
        if (s->client() == client && (IsShell(s) || IsLaunchpad(s) || IsDesk(s)))
            return true;

    return false;
}

bool Crystals::IsTopbarClient(const LClient *client) noexcept
{
    if (!client)
        return false;

    for (LSurface *s : compositor()->surfaces())
        if (s->client() == client && s->layerRole() && TopbarAutoHide::IsTopbar(*s->layerRole()))
            return true;

    return false;
}

bool Crystals::IsNotifications(LSurface *surface) noexcept
{
    if (!surface)
        return false;

    if (surface->parent())
        surface = surface->topmostParent();

    return surface->layerRole() && surface->layerRole()->scope().starts_with(NotificationsScopePrefix);
}

bool Crystals::NotificationCenterShownOn(const LOutput *output) noexcept
{
    for (LSurface *s : compositor()->surfaces())
        if (!s->parent() && s->mapped() && s->layerRole() && s->layerRole()->scope() == "cz-gazette-center" &&
            s->layerRole()->exclusiveOutput() == output)
            return true;

    return false;
}

void Crystals::restack() noexcept
{
    // raise() calls Surface::raised(), which calls this again
    if (m_restacking)
        return;

    m_restacking = true;

    // Raises (in their current order) the parentless surfaces of a layer for which @p pred holds,
    // unless they're already above the rest.
    const auto raiseAll = [this](LSurfaceLayer layer, auto pred)
    {
        const std::list<LSurface*> list { layers()[layer] };
        bool seen { false }, ordered { true };

        for (LSurface *s : list)
        {
            if (s->parent())
                continue;

            if (pred(s))
                seen = true;
            else if (seen)
            {
                ordered = false;
                break;
            }
        }

        if (ordered)
            return;

        for (LSurface *s : list)
            if (!s->parent() && pred(s))
                s->raise();
    };

    // The shell above the rest of the overlay layer (as in Scene: top bars, Launchpad, docks,
    // notifications, the input method's popups), the rest of the background layer above the desktop
    const auto isDock = [](LSurface *s){
        return IsShell(s) && !(s->layerRole() && TopbarAutoHide::IsTopbar(*s->layerRole()));
    };

    raiseAll(LLayerOverlay, [](LSurface *s){ return IsShell(s) || IsLaunchpad(s) || IsNotifications(s) || s->inputPopup(); });
    raiseAll(LLayerOverlay, [&](LSurface *s){ return IsLaunchpad(s) || isDock(s) || IsNotifications(s) || s->inputPopup(); });
    raiseAll(LLayerOverlay, [&](LSurface *s){ return isDock(s) || IsNotifications(s) || s->inputPopup(); });
    raiseAll(LLayerOverlay, [](LSurface *s){ return IsNotifications(s) || s->inputPopup(); });
    raiseAll(LLayerOverlay, [](LSurface *s){ return s->inputPopup() != nullptr; });
    raiseAll(LLayerBackground, [](LSurface *s){ return !IsDesk(s); });

    m_restacking = false;
}

Client *Crystals::deskClient() const noexcept
{
    for (LSurface *surface : surfaces())
        if (surface->mapped() && IsDesk(surface))
            return static_cast<Client*>(surface->client());

    return nullptr;
}

void Crystals::updateAppMenuGlobal() noexcept
{
    const auto protocols { heaven->barProtocols() };

    // Without a bar it stays: it may be restarting, and apps only look for it when they start
    if (protocols.isEmpty())
        return;

    if (protocols.has(HNMenuProtocol::DBusMenu))
    {
        if (!wellKnownGlobals.AppMenuManager)
            createGlobal<Protocols::AppMenu::GAppMenuManager>();
    }
    else if (wellKnownGlobals.AppMenuManager)
    {
        removeGlobal(wellKnownGlobals.AppMenuManager);
        wellKnownGlobals.AppMenuManager.reset();
    }
}

void Crystals::updateActiveHeavenClient() noexcept
{
    if (!heaven)
        return;

    // An app launched without windows (see appIdOwned())
    if (m_windowlessApp && !m_windowlessApp->dbusId.empty())
    {
        m_windowlessApp->setActiveHeavenClient(nullptr, m_windowlessAppId);
        return;
    }

    // A toplevel's menus, unless the desktop was clicked since it was activated (its deactivation
    // may still be pending). A dialog shown for another app (e.g. Desk's file chooser) shows its
    // own menus (named after that app by its process), but not its pid: the bar's Force Quit would
    // kill the process showing it instead of the app (see appClient()).
    LToplevelRole *toplevel { seat()->activeToplevel() };

    // None yet: the one picked to take over from a closed one, if it's still on its way
    if (!toplevel && m_activating && m_activating->surface() && m_activating->surface()->mapped() &&
        m_activating->pendingConfiguration().windowState.has(CZWinActivated))
        toplevel = m_activating;

    if (toplevel && !m_deskActive)
    {
        auto *own { static_cast<Client*>(toplevel->client()) };
        const std::string owner { toplevel->appId().empty() ? std::string {} : ShellBus::NameOwner(toplevel->appId()) };

        // The top bar's own (e.g. Force Quit): it tells them by its pid
        if (owner.empty() || owner == own->dbusId || IsTopbarClient(own))
            own->setActiveHeavenClient(toplevel);
        else
        {
            // The app's pid, if it's a client (else unknown: 0)
            pid_t pid {};

            if (auto *app { appClient(toplevel) }; app != own)
                app->credentials(&pid);

            own->setActiveHeavenClient(toplevel, {}, pid);
        }

        return;
    }

    // Nothing active: the desktop's menus (once Desk registered with Heaven).
    if (auto *desk { deskClient() }; desk && !desk->dbusId.empty())
        desk->setActiveHeavenClient(nullptr);
    else
        heaven->setActiveClient("");
}

Client *Crystals::appClient(LToplevelRole *toplevel) const noexcept
{
    auto *own { static_cast<Client*>(toplevel->client()) };
    const std::string &owner { toplevel->appId().empty() ? std::string {} : ShellBus::NameOwner(toplevel->appId()) };

    if (owner.empty() || owner == own->dbusId)
        return own;

    for (LClient *c : clients())
        if (auto *client { static_cast<Client*>(c) }; client->dbusId == owner)
            return client;

    return own;
}

void Crystals::appIdOwned(const std::string &appId) noexcept
{
    if (!Attention::IsUserLaunch(appId))
        return;

    // Its client, once it registered with Heaven (if later, it's checked again then)
    const std::string &owner { ShellBus::NameOwner(appId) };
    Client *app { nullptr };

    for (LClient *c : clients())
        if (auto *client { static_cast<Client*>(c) }; !owner.empty() && client->dbusId == owner)
            app = client;

    if (!app || m_windowlessApp == app)
        return;

    // It has windows (they're activated as usual), or a dialog shown for it is active already
    for (LSurface *s : surfaces())
        if (s->mapped() && s->toplevel() && s->client() == app)
            return;

    if (auto *toplevel { seat()->activeToplevel() }; toplevel && !m_deskActive && appClient(toplevel) == app)
        return;

    // The active app now: another app's window isn't active anymore (like activateDesk())
    if (auto *toplevel { seat()->activeToplevel() })
        toplevel->configureState(toplevel->pendingConfiguration().windowState & ~CZWinActivated);

    m_deskActive = false;
    m_windowlessApp = app;
    m_windowlessAppId = appId;
    updateActiveHeavenClient();
}

void Crystals::clientDestroyed(Client *client) noexcept
{
    if (m_windowlessApp != client)
        return;

    m_windowlessApp = nullptr;
    updateActiveHeavenClient();
}

void Crystals::setActivating(LToplevelRole *toplevel) noexcept
{
    m_activating.reset(toplevel);

    if (toplevel && !seat()->activeToplevel())
        updateActiveHeavenClient();
}

void Crystals::activateDesk() noexcept
{
    m_windowlessApp = nullptr;

    if (auto *toplevel { seat()->activeToplevel() })
        toplevel->configureState(toplevel->pendingConfiguration().windowState & ~CZWinActivated);

    if (m_deskActive)
        return;

    m_deskActive = true;
    updateActiveHeavenClient();
}

void Crystals::uninitialized() noexcept
{
    Volume::Clear();
    CaptureRequest::Clear();
    CaptureUI::Clear();
    ScreenRecorder::Clear();    // The movie is saved first
    FloatingThumbnail::Clear(); // Its screenshot too
    CaptureBus::Clear();
    ShellBus::Clear();
    KeyboardSettings::Clear();
    SleepLock::Clear();
    TrackpadSettings::Clear();
    MouseSettings::Clear();
    TabletSettings::Clear();
    Tiling::Clear();
    Snapping::Clear();
    Tabs::Clear();
    AccessibilitySettings::Clear();
    DisplaySettings::Clear();
    m_colorSchemeMonitor.reset();
    MinimizeAnimation::Clear();
    OpenFromIcon::Clear();
    Expose::Clear();
    ShowDesktop::Clear();
    FullscreenAnimation::Clear();
    Workspaces::Clear();
    DNDReturnAnimation::Clear();
    SSDTheme::Clear();
    MainQueue::Clear();
}

bool Crystals::globalsFilter(LClient *client, LGlobal *global)
{
    // They let a client read what's typed in the others, or type in them: not for sandboxed apps
    if (global == wellKnownGlobals.InputMethodManager || global == wellKnownGlobals.VirtualKeyboardManager)
        return static_cast<Client*>(client)->mayTypeInOthers();

    return true;
}

LFactoryObject *Crystals::createObjectRequest(LFactoryObject::Type objectType, const void *params)
{
    switch (objectType)
    {
    case LFactoryObject::Type::LDND:
        return new DND(params);
    case LFactoryObject::Type::LSurface:
        return new Surface(params);
    case LFactoryObject::Type::LSubsurfaceRole:
        return new SubsurfaceRole(params);
    case LFactoryObject::Type::LToplevelRole:
        return new ToplevelRole(params);
    case LFactoryObject::Type::LPopupRole:
        return new PopupRole(params);
    case LFactoryObject::Type::LInputPopupRole:
        return new InputPopupRole(params);
    case LFactoryObject::Type::LLayerRole:
        return new LayerRole(params);
    case LFactoryObject::Type::LOutput:
        return new Output(params);
    case LFactoryObject::Type::LSeat:
        return new Seat(params);
    case LFactoryObject::Type::LPointer:
        return new Pointer(params);
    case LFactoryObject::Type::LTablet:
        return new Tablet(params);
    case LFactoryObject::Type::LTouch:
        return new Touch(params);
    case LFactoryObject::Type::LActivationTokenManager:
        return new ActivationTokenManager(params);
    case LFactoryObject::Type::LKeyboard:
        return new Keyboard(params);
    case LFactoryObject::Type::LTextInput:
        return new TextInput(params);
    case LFactoryObject::Type::LBackgroundBlur:
        return new SurfaceBlurManager(params);
    case LFactoryObject::Type::LClient:
        return new Client(params);
    case LFactoryObject::Type::LSessionLockManager:
        return new SessionLockManager(params);
    case LFactoryObject::Type::LImageCaptureManager:
        return new CaptureManager(params);
    default:
        return nullptr;
    }
}

/******************************************* LIGHT / DARK *******************************************/

void Crystals::initColorScheme() noexcept
{
    m_colorSchemeMonitor = CZColorSchemeMonitor::GetOrMake();

    if (!m_colorSchemeMonitor)
        return;

    m_colorSchemeMonitor->onChanged.subscribe(this, [this](CZColorScheme scheme){ setColorScheme(scheme); });

    if (m_colorSchemeMonitor->known())
        setColorScheme(m_colorSchemeMonitor->colorScheme());
}

void Crystals::setColorScheme(CZColorScheme scheme) noexcept
{
    if (scheme == CZColorScheme::Unknown)
        scheme = CZColorScheme::Light;

    if (m_colorScheme == scheme)
        return;

    m_colorScheme = scheme;
    Log(CZInfo, CZLN, "Color scheme: {}", scheme == CZColorScheme::Dark ? "dark" : "light");

    // Kay nodes (e.g. the window buttons) through the scene...
    if (this->scene && this->scene->scene)
    {
        const CZColorSchemeEvent event { scheme };
        CZCore::Get()->sendEvent(event, *this->scene->scene);
    }

    // ...and the decorations' own colors
    for (Surface *surface : GetSurfaces())
        if (surface->toplevel())
            static_cast<ToplevelRole*>(surface->toplevel())->updateDecorations();

    for (LOutput *output : outputs())
        output->repaint();
}
