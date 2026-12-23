#include <Core/Tabs.h>
#include <Core/Crystals.h>
#include <Core/ShellBus.h>
#include <Core/Snapping.h>
#include <Core/Tiling.h>
#include <Core/Workspaces.h>
#include <Decorations/SSDTheme.h>
#include <Effects/Expose.h>
#include <Effects/MinimizeAnimation.h>
#include <Effects/ShowDesktop.h>
#include <Effects/TopbarAutoHide.h>
#include <Roles/Surface.h>
#include <Roles/ToplevelRole.h>
#include <Scene/Scene.h>
#include <Seat/Output.h>
#include <Louvre/Louvre.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LPopupRole.h>
#include <Louvre/Roles/LToplevelMoveSession.h>
#include <Louvre/Roles/LToplevelResizeSession.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LPointer.h>
#include <Louvre/Seat/LSeat.h>
#include <AK/AKTheme.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKImage.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKSolidColor.h>
#include <AK/Nodes/AKText.h>
#include <CZ/Ream/RPainter.h>
#include <CZ/Ream/RPass.h>
#include <CZ/Ream/RSurface.h>
#include <CZ/skia/core/SkCanvas.h>
#include <AK/Nodes/AKWindowButton.h>
#include <CZ/AssetBroker/ABCore.h>
#include <CZ/AssetBroker/ABIconKey.h>
#include <CZ/Core/CZLinearAnimation.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/CZWeak.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <chrono>
#include <string>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

// The bar (logical px): a rounded strip on its own, apart from the window under it
// A window that got the size for its group's new place but still draws the old one: how long the group waits for it.
static constexpr UInt32 LateSizeMs { 400 };

static constexpr Int32 Inset { 4 };             // Around the tabs
static constexpr Int32 TabHeight { 26 };
static constexpr Int32 BarH { TabHeight + Inset * 2 };
static constexpr Int32 BarGap { 4 };            // Between the bar and its window, and under the menu bar when snapped at the top
static constexpr Int32 BarRoom { BarH + BarGap }; // What it takes above its window
static constexpr Int32 CornerRadius { AKTheme::WindowBorderRadius }; // The bar's, as the windows'
static constexpr Int32 ShownRadius { CornerRadius - Inset }; // The tabs', concentric
static constexpr Int32 TabPadding { 10 };
static constexpr Int32 IconSize { 20 };           // The dock's
static constexpr Int32 TitleSize { 13 };          // The menu bar's text size
static constexpr Int32 DragStart { 8 };         // A press on a tab becomes a drag this far
static constexpr Int32 PullOut { 16 };          // A dragged tab this far above or below the bar leaves the group
static constexpr UInt32 SlideMs { 150 };        // The other tabs sliding aside
static constexpr UInt32 TipMs { 500 };          // The pointer resting on a tab before its whole title shows

static constexpr Int32 CsdTitlebar { 38 };      // A client-decorated window's title bar, as far as we know
static constexpr Int32 ParkY { 100000 };

// The menu bar's material (Marco's MBlurMaterial::MenuBar): the bar is one with it
static constexpr SkScalar BlurRadius { 24.f };
static constexpr SkScalar BlurSaturation { 1.8f };
static constexpr SkColor BlurTintLight { 0x99F6F6F6 };
static constexpr SkColor BlurTintDark { 0x8C1E1E1E };

static const CZAdaptiveColor ShownTab   { 0xBFFFFFFF, 0x1AFFFFFF };
static const CZAdaptiveColor ShownTitle { 0xD9000000, 0xFFFFFFFF };
static const CZAdaptiveColor OtherTitle { 0xB3000000, 0xB3FFFFFF };
static const CZAdaptiveColor TabLine    { 0x2E000000, 0x2EFFFFFF };

namespace
{
struct Tab
{
    Tab(AKNode *parent) noexcept : box(YGFlexDirectionRow, false, parent) {}
    AKContainer box;
    AKRoundSolidColor back { CZAdaptiveColor(SK_ColorTRANSPARENT), CZBorderRadius(ShownRadius), &box };
    AKImage icon { &box };
    AKText title { "", &box };
    AKSolidColor line { CZAdaptiveColor(SK_ColorTRANSPARENT), &box };
    Float32 x { 0 }, from { 0 }, to { 0 };  // Its left (bar coordinates): now, and sliding from/to
};

struct Bar
{
    AKContainer root;
    AKBackgroundBlurEffect blur { &root };   // The menu bar's material, clipped to the bar's shape
    AKImage still { &root };    // The blur as last shown, instead of it in snapshots (see SnapshotBegins())
    std::vector<std::unique_ptr<Tab>> tabs;
    AKRoundSolidColor place { CZAdaptiveColor(SK_ColorTRANSPARENT), CZBorderRadius(ShownRadius), &root }; // Where a dragged tab lands
    AKWindowButton close { AKWindowButton::Close, &root }, minimize { AKWindowButton::Minimize, &root };
    Int32 x0 { 0 };             // The first tab's left
    Float32 tabW { 1 };
    SkIRect rect {};            // Global, as last laid out
};

struct Group
{
    Group() noexcept
    {
        static UInt32 last { 0 };
        id = ++last;
    }

    ~Group()
    {
        if (!announced.empty())
            ShellBus::EmitTabGroupMinimized(id, {}, 0);
    }

    std::vector<CZWeak<ToplevelRole>> members;
    size_t shown { 0 };
    Int32 space { BarRoom };  // Above the windows: the bar and its gap, and the one under the menu bar if any
    Bar bar;

    // Minimised as one (see MinimizeGroup()): the dock shows it (see ShellBus)
    UInt32 id;                      // For the dock
    bool minimizing { false };      // About to
    bool minimized { false };
    std::string announced;          // What the dock was told it has, empty: nothing
    SkIRect dockRect {};            // Where the dock shows it, or did last (in its surface). Empty: not told yet

    // Given another place: it goes there once its shown window has the size for it (see PlaceWhenReady())
    struct Next
    {
        SkIRect rect;   // Of the window, its title bar included
        UInt32 serial;  // Of the configuration that size was sent in
        SkISize was;    // Its size until then
    };

    std::optional<Next> next;
    CZTimer nextTimer;

    std::chrono::steady_clock::time_point quietUntil {}; // Just restored: its windows' activations don't switch tabs

    ToplevelRole *shownWindow() const noexcept { return shown < members.size() ? members[shown].get() : nullptr; }
};

struct Press
{
    Group *group { nullptr };
    Int32 tab { -1 };           // -1: the bar itself
    enum Part { None, TabPart, Minimize, Close, ButtonsPart /* Between them */, BarPart } part { None };
    SkPoint at {};
    std::shared_ptr<CZEvent> event;
    bool inside { true };       // Close and Minimize: the pointer is still on the button
    bool dragging { false };    // TabPart: picked up
    Float32 grabDx { 0 };       // Pointer to the tab's left
    Int32 target { 0 };         // The slot it would land in
};

struct Tip
{
    AKRoundSolidColor back { CZAdaptiveColor(0xF22A2A2A, 0xF22A2A2A), CZBorderRadius(6) };
    AKText text { "", &back };
};
}

static void SlideStep(CZAnimation *slide) noexcept;

namespace
{
struct State
{
    std::vector<std::unique_ptr<Group>> groups;
    Press press;
    bool busy { false };            // Taking the minimised state back from a window (see MinimizedChanged())
    CZLinearAnimation slide { SlideMs, SlideStep, SlideStep };

    Group *hoverButtons { nullptr };    // The bar whose buttons the pointer is over

    // The tab the pointer rests on
    Group *hoverGroup { nullptr };
    Int32 hoverTab { -1 };
    CZTimer tipTimer;
    std::unique_ptr<Tip> tip;
};
}

static std::unique_ptr<State> s;

static State &St() noexcept
{
    if (!s)
        s = std::make_unique<State>();

    return *s;
}

/* --------------------------------- Helpers --------------------------------- */

static Group *GroupOf(const ToplevelRole *toplevel) noexcept
{
    if (!s || !toplevel)
        return nullptr;

    for (auto &g : s->groups)
        for (auto &m : g->members)
            if (m.get() == toplevel)
                return g.get();

    return nullptr;
}

static Int32 IndexOf(Group &g, const ToplevelRole *toplevel) noexcept
{
    for (size_t i = 0; i < g.members.size(); i++)
        if (g.members[i].get() == toplevel)
            return Int32(i);

    return -1;
}

// The window as seen: its title bar included (global).
static SkIRect WindowRect(ToplevelRole &t) noexcept
{
    if (!t.surface())
        return {};

    const SkIPoint pos { t.surface()->pos() };
    return SkIRect::MakeXYWH(pos.x(), pos.y(), t.windowGeometry().width(), t.windowGeometry().height() + t.titlebarHeight());
}

// Where the shown window of the group is, or is about to be (see PlaceWhenReady()).
static SkIRect GroupRect(const Group &g, ToplevelRole &shown) noexcept
{
    return g.next ? g.next->rect : WindowRect(shown);
}

static LOutput *OutputOfRect(const SkIRect &rect) noexcept
{
    for (LOutput *o : compositor()->outputs())
        if (o->rect().contains(rect.x() + rect.width() / 2, rect.y()))
            return o;

    return cursor()->output();
}

static SkIRect Area(LOutput *output) noexcept
{
    return output ? SkIRect::MakePtSize(output->pos() + output->availableGeometry().topLeft(), output->availableGeometry().size()) : SkIRect {};
}

static void Place(ToplevelRole &t, const SkIRect &rect) noexcept
{
    if (!t.surface())
        return;

    t.surface()->setPos(rect.topLeft());
    t.configureSize(std::max(1, rect.width()), std::max(1, rect.height() - t.pendingTitlebarHeight()));
}

static void Repaint(ToplevelRole &t) noexcept
{
    if (auto *surface { static_cast<Surface*>(t.surface()) })
    {
        surface->view.syncPos();
        surface->repaintOutputs();
    }
}

// Hidden or shown, and where it is: it and its dialogs, once its group was minimised or restored.
static void SyncFamily(ToplevelRole &t) noexcept
{
    if (auto *surface { static_cast<Surface*>(t.surface()) })
        surface->view.syncVisibility();

    Repaint(t);

    for (LToplevelRole *child : t.childToplevels())
        SyncFamily(*static_cast<ToplevelRole*>(child));
}

static void Raise(ToplevelRole &t) noexcept
{
    // Not closing Exposé onto it (e.g. it took the place of a tab closed there)
    if (Expose::Active())
        t.configureState(t.pendingConfiguration().windowState | CZWinActivated);
    // Nor leaving Show Desktop if it's the active one already (e.g. a hidden tab of its group was closed)
    else if (seat()->activeToplevel() != &t || !t.pendingConfiguration().windowState.has(CZWinActivated))
        t.activateRequest();

    if (t.surface())
        t.surface()->raise();
}

/* --------------------------------- The bar --------------------------------- */

static std::shared_ptr<RImage> IconOf(ToplevelRole &t) noexcept
{
    LOutput *output { cursor()->output() };
    const Int32 scale { std::max(1, Int32(std::ceil(output ? output->scale() : 1.f))) };
    const ABIconKey key { ABIconKey::App(t.appId(), IconSize, scale) }; // As the dock shows it
    return GetCompositor()->assetBroker->icon(key, { IconSize * scale, IconSize * scale });
}

/* The buttons at the start of the bar: close and minimise, right above the window's own (see SSD) */

static SkIRect ButtonsRect() noexcept
{
    const SkISize b { AKTheme::WindowButtonSize };
    return SkIRect::MakeXYWH(SSDTheme::ButtonsInset, (BarH - b.height()) / 2, b.width() * 2 + AKTheme::WindowButtonGap, b.height());
}

// Where the tabs start
static Int32 TabsX() noexcept
{
    return ButtonsRect().right() + SSDTheme::ButtonsInset;
}

// Like the decorations' (see SSD::updateButtons()): colored while the window is active, the symbols
// while the pointer is over them, the pressed one looks so while the pointer is on it
static void UpdateButtons(Group &g) noexcept
{
    const ToplevelRole *shown { g.shownWindow() };
    const bool active { shown && shown->isActivated() };
    const Press *press { s && s->press.group == &g && s->press.inside ? &s->press : nullptr };

    const auto stateOf = [&](Press::Part part) {
        return press && press->part == part ? AKWindowButton::Pressed :
               s && s->hoverButtons == &g   ? AKWindowButton::Hover :
               active                       ? AKWindowButton::Normal : AKWindowButton::Disabled;
    };

    g.bar.close.setState(stateOf(Press::Close));
    g.bar.minimize.setState(stateOf(Press::Minimize));
}

static void ArrangeDrag(Group &g, bool slide) noexcept;

static void Layout(Group &g) noexcept
{
    ToplevelRole *shown { g.shownWindow() };
    Bar &bar { g.bar };

    // Hidden with its window, and still in the picture of it that flies away (see MinimizeAnimation)
    if (g.minimized)
        return;

    if (!shown || !shown->surface() || shown->isFullscreen())
    {
        bar.root.setVisible(false);
        return;
    }

    auto *surface { static_cast<Surface*>(shown->surface()) };
    SurfaceView &view { surface->view };

    // In the shown window's view, above its content and decorations, below its popups (see SSD)
    if (bar.root.parent() != &view)
    {
        bar.root.layout().setPositionType(YGPositionTypeAbsolute);
        bar.blur.setBlurRadius(BlurRadius);
        bar.blur.setMaterial(CZColorScheme::Light, { BlurSaturation, SkColor4f::FromColor(BlurTintLight) });
        bar.blur.setMaterial(CZColorScheme::Dark,  { BlurSaturation, SkColor4f::FromColor(BlurTintDark) });

        // Their input is ours (see HitAt())
        for (AKWindowButton *button : { &bar.close, &bar.minimize })
        {
            button->setPassive();
            button->layout().setPositionType(YGPositionTypeAbsolute);
        }

        bar.place.layout().setPositionType(YGPositionTypeAbsolute);
        bar.place.setPassive();
        bar.place.setStrokeColor(TabLine);
        bar.place.setStrokeWidth(1);
        bar.place.setVisible(false);
        bar.still.setPassive();
        bar.still.setVisible(false);
        bar.still.layout().setPositionType(YGPositionTypeAbsolute);
        bar.still.layout().setPosition(YGEdgeLeft, 0.f);
        bar.still.layout().setPosition(YGEdgeTop, 0.f);
        bar.still.layout().setWidthPercent(100.f);
        bar.still.layout().setHeightPercent(100.f);
        bar.root.insertBefore(&view.popups);
    }

    const SkIRect win { WindowRect(*shown) };
    const Int32 width { win.width() };
    bar.rect = SkIRect::MakeXYWH(win.x(), win.y() - BarRoom, width, BarH);

    bar.blur.setRoundRectClip(CZRRect(SkIRect::MakeWH(width, BarH), CornerRadius, CornerRadius, CornerRadius, CornerRadius));
    bar.blur.setColorScheme(GetCompositor()->colorScheme());

    // Bar coordinates: the window's top-left in its view is its window geometry's, above the title bar
    const SkIRect wg { shown->windowGeometry() };
    bar.root.layout().setPosition(YGEdgeLeft, wg.x());
    bar.root.layout().setPosition(YGEdgeTop, wg.y() - shown->titlebarHeight() - BarRoom);
    bar.root.layout().setWidth(width);
    bar.root.layout().setHeight(BarH);

    // The tabs share the bar from the buttons on, less the inset
    while (bar.tabs.size() < g.members.size())
    {
        auto tab { std::make_unique<Tab>(&bar.root) };
        tab->box.layout().setPositionType(YGPositionTypeAbsolute);
        tab->box.setPassive();
        tab->back.setPassive();
        tab->back.layout().setPositionType(YGPositionTypeAbsolute);
        tab->icon.setPassive();
        tab->icon.layout().setPositionType(YGPositionTypeAbsolute);
        tab->title.setPassive();
        tab->title.layout().setPositionType(YGPositionTypeAbsolute);
        tab->title.setFontSize(TitleSize);
        tab->title.setTruncates(true);
        tab->line.setPassive();
        tab->line.layout().setPositionType(YGPositionTypeAbsolute);
        bar.tabs.push_back(std::move(tab));
    }

    while (bar.tabs.size() > g.members.size())
        bar.tabs.pop_back();

    const Int32 x0 { TabsX() };
    const Float32 tabW { std::max(1.f, Float32(width - Inset - x0) / Float32(g.members.size())) };
    bar.x0 = x0;
    bar.tabW = tabW;

    for (size_t i = 0; i < g.members.size(); i++)
    {
        ToplevelRole *m { g.members[i].get() };
        Tab &tab { *bar.tabs[i] };
        const bool on { i == g.shown };
        const Int32 x { Int32(std::lround(x0 + tabW * i)) }, w { Int32(std::lround(x0 + tabW * (i + 1))) - x };

        tab.x = tab.from = tab.to = Float32(x);
        tab.box.layout().setPosition(YGEdgeLeft, x);
        tab.box.layout().setPosition(YGEdgeTop, Inset);
        tab.box.layout().setWidth(w);
        tab.box.layout().setHeight(TabHeight);

        tab.back.setBackgroundColor(on ? ShownTab : CZAdaptiveColor(SK_ColorTRANSPARENT));
        tab.back.layout().setPosition(YGEdgeLeft, 0.f);
        tab.back.layout().setPosition(YGEdgeTop, 0.f);
        tab.back.layout().setWidth(w);
        tab.back.layout().setHeight(TabHeight);

        tab.icon.layout().setPosition(YGEdgeLeft, TabPadding);
        tab.icon.layout().setPosition(YGEdgeTop, (TabHeight - IconSize) / 2.f);
        tab.icon.layout().setWidth(IconSize);
        tab.icon.layout().setHeight(IconSize);

        if (m && m->surface())
        {
            tab.icon.setImage(IconOf(*m));
            tab.title.setText(m->title().empty() ? m->appId() : m->title());
        }

        tab.title.setTextColor(on ? ShownTitle : OtherTitle);
        tab.title.setFontStyle(SkFontStyle(on ? SkFontStyle::kSemiBold_Weight : SkFontStyle::kMedium_Weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));
        tab.title.layout().setPosition(YGEdgeLeft, TabPadding + IconSize + 8);
        tab.title.layout().setPosition(YGEdgeTop, (TabHeight - TitleSize - 4) / 2.f);
        // Not its width: the text sets it to its own each time it or its style changes
        tab.title.layout().setMaxWidth(std::max(1, w - (TabPadding + IconSize + 8) - TabPadding));

        // A thin line before a tab, unless it or the one before is the shown one
        const bool line { i > 0 && !on && i - 1 != g.shown };
        tab.line.setColor(line ? TabLine : CZAdaptiveColor(SK_ColorTRANSPARENT));
        tab.line.layout().setPosition(YGEdgeLeft, 0.f);
        tab.line.layout().setPosition(YGEdgeTop, 8.f);
        tab.line.layout().setWidth(1.f);
        tab.line.layout().setHeight(TabHeight - 16);
    }

    const SkIRect buttons { ButtonsRect() };
    bar.close.layout().setPosition(YGEdgeLeft, buttons.left());
    bar.close.layout().setPosition(YGEdgeTop, buttons.top());
    bar.minimize.layout().setPosition(YGEdgeLeft, buttons.right() - AKTheme::WindowButtonSize.width());
    bar.minimize.layout().setPosition(YGEdgeTop, buttons.top());
    UpdateButtons(g);

    bar.place.setVisible(false);
    bar.root.setVisible(true);

    // A tab is being dragged along it: the others keep the room they made
    if (s && s->press.dragging && s->press.group == &g)
        ArrangeDrag(g, false);

    surface->repaintOutputs();
}

/* --------------------------------- Groups --------------------------------- */

static bool Maximized(const ToplevelRole &t) noexcept
{
    return t.pendingConfiguration().windowState.has(CZWinMaximized);
}

// Windows of a group don't keep the maximized state: the group fills the area instead (see Snapping::Fill()).
static void ClearMaximized(ToplevelRole &t) noexcept
{
    if (Maximized(t))
        t.configureState(t.pendingConfiguration().windowState & ~CZWinMaximized);
}

// Louvre puts a window that's no longer maximized at its prevRect, once its client knows: where it is by then.
static void StaysHere(ToplevelRole &t) noexcept
{
    if (t.isMaximized() && t.surface())
        t.prevRect = SkIRect::MakePtSize(t.surface()->pos(), t.pendingConfiguration().size);
}

static void Show(Group &g, size_t index, const SkIRect *place = nullptr) noexcept
{
    if (index >= g.members.size())
        return;

    ToplevelRole *was { g.shownWindow() };
    ToplevelRole *now { g.members[index].get() };

    if (!now)
        return;

    const std::optional<Group::Next> next { g.next };
    g.next.reset();

    if (was && was != now && was->surface() && now->surface())
    {
        // At the same place and size (given when the shown one was just configured: its size is still the old one)
        const SkIRect rect { place ? *place : WindowRect(*was) };
        Place(*now, rect);
        now->desktopId = was->desktopId;
    }

    g.shown = index;

    if (was && was != now)
    {
        Snapping::TakesPlace(*was, *now);

        // On its way to another place: this one goes there instead
        if (!next)
            Snapping::KeepFilled(*now, OutputOfRect(WindowRect(*was))); // The shown one may not be at its size yet
        else
            Tabs::PlaceWhenReady(*now, next->rect, g.space);

        StaysHere(*now);
    }
    else if (next && was == now)
        g.next = next;

    ShowDesktop::TabChanged(was, now);

    for (auto &m : g.members)
        if (m.get())
            Repaint(*m.get());

    Raise(*now);
    Layout(g);
    Expose::WindowsChanged(); // It shows this one instead
}

// One window left (or none): the group comes apart, the window takes the whole place again.
// @p activate: and it's the active one (not when another was taken out, see Leave()).
static void Dissolve(Group &g, bool activate = true) noexcept
{
    ToplevelRole *shown { g.shownWindow() };
    const Int32 space { g.space };
    const SkIRect rect { shown ? GroupRect(g, *shown) : SkIRect {} };
    std::vector<ToplevelRole*> members;

    for (auto &m : g.members)
        if (m.get())
            members.push_back(m.get());

    g.bar.root.setParent(nullptr);

    for (auto it = s->groups.begin(); it != s->groups.end(); it++)
        if (it->get() == &g)
        {
            s->groups.erase(it);
            break;
        }

    // The whole place again, for the shown one and those parked behind it
    SkIRect whole {};

    if (shown && shown->surface() && !shown->isFullscreen())
        whole = SkIRect::MakeXYWH(rect.x(), rect.y() - space, rect.width(), rect.height() + space - shown->titlebarHeight());

    // Snapped: its whole cell
    if (const SkIRect cell { whole.isEmpty() ? SkIRect {} : Snapping::Cell(*shown) }; !cell.isEmpty())
        whole = SkIRect::MakeXYWH(cell.x(), cell.y(), cell.width(), cell.height() - shown->pendingTitlebarHeight());

    for (ToplevelRole *m : members)
    {
        if (shown && m != shown)
            Snapping::TakesPlace(*shown, *m, true);

        if (!whole.isEmpty() && m->surface() && !m->isFullscreen())
            Place(*m, SkIRect::MakeXYWH(whole.x(), whole.y(), whole.width(), whole.height() + m->pendingTitlebarHeight()));

        Repaint(*m);
    }

    if (!shown || shown->isMinimized())
        return;

    if (activate)
        Raise(*shown);
    else if (shown->surface())
        shown->surface()->raise();
}

static void Announce(Group &g, bool again = false) noexcept;

// @p goesOn: it's still there (taken out by the user), and stays the active window: the one shown
// in its place would be raised over it once its client gets activated.
static void Leave(ToplevelRole &toplevel, bool goesOn) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g)
        return;

    const Int32 index { IndexOf(*g, &toplevel) };
    const bool wasShown { size_t(index) == g->shown };
    const SkIRect rect { wasShown ? GroupRect(*g, toplevel) : WindowRect(toplevel) };
    g->members.erase(g->members.begin() + index);

    // Gone ones (destroyed windows) too
    std::erase_if(g->members, [](const CZWeak<ToplevelRole> &m) { return !m.get(); });

    if (g->members.size() <= 1)
    {
        if (wasShown && !g->members.empty() && g->members[0].get())
        {
            // The one left takes the place of the one leaving
            ToplevelRole &left { *g->members[0].get() };
            g->shown = 0;
            Snapping::TakesPlace(toplevel, left);
            ShowDesktop::TabChanged(&toplevel, &left);
            Place(left, SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), rect.height() - toplevel.titlebarHeight() + left.pendingTitlebarHeight()));
        }
        else if (!g->members.empty())
            g->shown = 0;

        // Waiting in the dock: the one left stays away, minimised to the dock like any other
        // window (still hidden with its group here: without its animation)
        ToplevelRole *left { g->minimized && !g->members.empty() ? g->members[0].get() : nullptr };

        if (left)
            left->setMinimized(true);

        Repaint(toplevel);
        Dissolve(*g, !goesOn);

        if (left)
            SyncFamily(*left);

        return;
    }

    // Waiting in the dock: one less in it
    if (g->minimized)
    {
        if (wasShown)
        {
            g->shown = std::min(size_t(index), g->members.size() - 1);

            if (ToplevelRole *now { g->shownWindow() }; now && now->surface())
            {
                Snapping::TakesPlace(toplevel, *now);
                g->next.reset();
                Place(*now, SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), rect.height() - toplevel.titlebarHeight() + now->pendingTitlebarHeight()));
            }
        }
        else if (size_t(index) < g->shown)
            g->shown--;

        Announce(*g);
        return;
    }

    if (wasShown)
    {
        // The neighbour takes its place
        g->shown = std::min(size_t(index), g->members.size() - 1);
        ToplevelRole *now { g->shownWindow() };

        if (now && now->surface())
        {
            Snapping::TakesPlace(toplevel, *now);
            g->next.reset();
            ShowDesktop::TabChanged(&toplevel, now);
            Place(*now, SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), rect.height() - toplevel.titlebarHeight() + now->pendingTitlebarHeight()));
            Repaint(*now);

            if (goesOn)
                now->surface()->raise();
            else
                Raise(*now);
        }
    }
    else if (size_t(index) < g->shown)
        g->shown--;

    Repaint(toplevel);
    Layout(*g);
}

void Tabs::Join(ToplevelRole &window, ToplevelRole &target) noexcept
{
    if (&window == &target || !window.surface() || !target.surface())
        return;

    // Leaving its own group first
    if (GroupOf(&window))
        Leave(window, true);

    Group *g { GroupOf(&target) };
    SkIRect place {};
    bool made { false };

    if (!g)
    {
        // A new group: the bar takes the top of the target's place
        auto &fresh { St().groups.emplace_back(std::make_unique<Group>()) };
        g = fresh.get();
        g->members.emplace_back(&target);
        g->shown = 0;

        made = true;

        if (Maximized(target))
        {
            // It fills the area without the state, the bar takes the top of its place
            const SkIRect back { target.prevRect };
            ClearMaximized(target);
            Snapping::Fill(target, &back);
            StaysHere(target);
            const SkISize size { target.pendingConfiguration().size };
            place = SkIRect::MakePtSize(target.surface()->pos(), SkISize::Make(size.width(), size.height() + target.pendingTitlebarHeight()));
        }
        else
        {
            // Snapped: the bar takes the top of its cell, never over the one above
            const SkIRect cell { Snapping::Cell(target) };
            const SkIRect rect { cell.isEmpty() ? WindowRect(target) : cell };
            const SkIRect area { Area(OutputOfRect(rect)) };
            g->space = BarSpace(rect, OutputOfRect(rect));
            const Int32 down { !cell.isEmpty() || rect.top() <= area.top() ? g->space : (rect.top() - BarRoom < area.top() ? area.top() + BarRoom - rect.top() : 0) };

            // Off the top of the screen it couldn't be grabbed: then the window gives up the room
            place = SkIRect::MakeXYWH(rect.x(), rect.y() + down, rect.width(), rect.height() - down);

            if (down > 0)
                Place(target, place);
        }
    }

    ClearMaximized(window);
    window.desktopId = target.desktopId;
    g->members.emplace_back(&window);
    Show(*g, g->members.size() - 1, made ? &place : nullptr);
}

/* --------------------------------- Queries --------------------------------- */

// The minimised group of a window, or of the one it's a dialog of.
static Group *MinimizedGroupOf(const LSurface *surface) noexcept
{
    if (!s || std::none_of(s->groups.begin(), s->groups.end(), [](const auto &g) { return g->minimized; }))
        return nullptr;

    for (; surface; surface = surface->parent())
        if (Group *g { GroupOf(static_cast<const ToplevelRole*>(surface->toplevel())) }; g && g->minimized)
            return g;

    return nullptr;
}

bool Tabs::Grouped(const ToplevelRole &toplevel) noexcept
{
    return GroupOf(&toplevel) != nullptr;
}

std::vector<ToplevelRole*> Tabs::Members(ToplevelRole &toplevel) noexcept
{
    std::vector<ToplevelRole*> members;
    Group *g { GroupOf(&toplevel) };

    if (!g)
        return { &toplevel };

    for (auto &m : g->members)
        if (m.get() && m.get() != g->shownWindow())
            members.push_back(m.get());

    if (g->shownWindow())
        members.push_back(g->shownWindow());

    return members;
}

const ToplevelRole *Tabs::Shown(const ToplevelRole &toplevel) noexcept
{
    const Group *g { GroupOf(&toplevel) };
    return g ? g->shownWindow() : &toplevel;
}

bool Tabs::Select(ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g || g->minimized || g->shownWindow() == &toplevel)
        return false;

    Show(*g, size_t(IndexOf(*g, &toplevel)));
    return true;
}

Int32 Tabs::BarAbove(const ToplevelRole &toplevel) noexcept
{
    const Group *g { GroupOf(&toplevel) };
    return g && g->shownWindow() == &toplevel && g->bar.root.visible() ? BarRoom : 0;
}

UInt64 Tabs::BarSignature(const ToplevelRole &toplevel) noexcept
{
    if (BarAbove(toplevel) == 0)
        return 0;

    const Group &g { *GroupOf(&toplevel) };
    std::string shows { std::to_string(g.shown) };

    for (auto &m : g.members)
        if (m.get())
            shows += '\n' + m.get()->appId() + '\t' + m.get()->title();

    return std::hash<std::string>{}(shows) | 1;
}

bool Tabs::Parked(const ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };
    return g && (g->minimized || g->shownWindow() != &toplevel);
}

SkIPoint Tabs::ParkOffset(const LSurface *surface) noexcept
{
    if (!s || !surface || !surface->toplevel())
        return {};

    return Parked(*static_cast<const ToplevelRole*>(surface->toplevel())) || Minimized(surface) ? SkIPoint::Make(0, ParkY) : SkIPoint {};
}

bool Tabs::Minimized(const LSurface *surface) noexcept
{
    return MinimizedGroupOf(surface) != nullptr;
}

Int32 Tabs::BarHeight() noexcept
{
    return BarRoom;
}

Int32 Tabs::BarSpace(const SkIRect &rect, LOutput *output) noexcept
{
    return rect.top() <= Area(output).top() ? TopBarSpace() : BarRoom;
}

Int32 Tabs::TopBarSpace() noexcept
{
    return BarGap + BarRoom;
}

void Tabs::RaiseShown(ToplevelRole &toplevel) noexcept
{
    if (Group *g { GroupOf(&toplevel) })
        if (ToplevelRole *shown { g->shownWindow() }; shown && shown != &toplevel && shown->surface())
            shown->surface()->raise();
}

void Tabs::SetBarSpace(ToplevelRole &toplevel, Int32 space) noexcept
{
    if (Group *g { GroupOf(&toplevel) })
    {
        g->space = space;
        Layout(*g);
    }
}

// Its shown window has the size for its new place (or won't take it): the group goes there.
static void Arrive(Group &g) noexcept
{
    ToplevelRole *shown { g.shownWindow() };

    if (!g.next || !shown || !shown->surface())
        return;

    const SkIRect rect { g.next->rect };
    g.next.reset();
    g.nextTimer.stop(false);

    // Unless its screen went away meanwhile
    for (LOutput *o : compositor()->outputs())
        if (SkIRect::Intersects(o->rect(), rect))
        {
            shown->surface()->setPos(rect.topLeft());
            break;
        }

    StaysHere(*shown);
    Layout(g);
}

void Tabs::PlaceWhenReady(ToplevelRole &toplevel, const SkIRect &rect, Int32 space) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g || g->shownWindow() != &toplevel || !toplevel.surface())
        return;

    g->space = space;
    g->nextTimer.stop(false);
    toplevel.configureSize(std::max(1, rect.width()), std::max(1, rect.height() - toplevel.pendingTitlebarHeight()));
    g->next = Group::Next { rect, toplevel.pendingConfiguration().serial, toplevel.windowGeometry().size() };

    // It has that size already: nothing to wait for
    if (WindowRect(toplevel).size() == rect.size())
        Arrive(*g);
}

SkIRect Tabs::NextPlace(const ToplevelRole &toplevel) noexcept
{
    const Group *g { GroupOf(&toplevel) };
    return g && g->next && g->shownWindow() == &toplevel ? g->next->rect : SkIRect {};
}

void Tabs::StayHere(ToplevelRole &toplevel) noexcept
{
    if (Group *g { GroupOf(&toplevel) })
    {
        g->next.reset();
        g->nextTimer.stop(false);
    }
}

bool Tabs::SnapshotBegins(const LSurface &surface, Int32 scale) noexcept
{
    auto *toplevel { static_cast<ToplevelRole*>(const_cast<LSurface&>(surface).toplevel()) };
    Group *g { GroupOf(toplevel) };

    if (!g || g->shownWindow() != toplevel || !g->bar.root.visible() || !g->bar.blur.visible() || g->bar.rect.isEmpty())
        return false;

    // As last shown. Never shown yet: as rendered there, its tint alone
    const SkISize px { g->bar.rect.width() * scale, g->bar.rect.height() * scale };
    auto image { RSurface::Make(px, 1, true) };
    auto pass { image ? image->beginPass(RPassCap_Painter | RPassCap_SkCanvas) : nullptr };

    if (!pass)
        return false;

    auto *painter { pass->getPainter() };
    painter->setBlendMode(RBlendMode::Src);
    painter->setColor(SK_ColorTRANSPARENT);
    painter->drawColor(SkRegion(SkIRect::MakeSize(px)));

    SkCanvas &c { *pass->getCanvas() };
    c.save();
    c.scale(scale, scale);
    const bool drawn { g->bar.blur.drawBlurred(c) };
    c.restore();
    pass.reset();

    if (!drawn)
        return false;

    g->bar.still.setImage(image->image());
    g->bar.still.setVisible(true);
    g->bar.blur.setVisible(false);
    return true;
}

void Tabs::SnapshotEnds(const LSurface &surface) noexcept
{
    if (Group *g { GroupOf(static_cast<const ToplevelRole*>(surface.toplevel())) })
    {
        g->bar.still.setVisible(false);
        g->bar.still.setImage(nullptr);
        g->bar.blur.setVisible(true);
    }
}

SkISize Tabs::MinSize(const ToplevelRole &toplevel) noexcept
{
    SkISize min { toplevel.minSize() };

    if (const Group *g { GroupOf(&toplevel) })
        for (const auto &member : g->members)
            if (const ToplevelRole *m { member.get() })
            {
                min.fWidth = std::max(min.width(), m->minSize().width());
                min.fHeight = std::max(min.height(), m->minSize().height() + m->titlebarHeight() - toplevel.titlebarHeight());
            }

    return min;
}

ToplevelRole *Tabs::DropTarget(ToplevelRole &moving, SkIRect *titlebar) noexcept
{
    if (!Snapping::TabsEnabled())
        return nullptr;

    const SkPoint p { cursor()->pos() };
    const Int32 x { Int32(p.x()) }, y { Int32(p.y()) };

    // The topmost window under the pointer, below the moving one
    for (auto L = compositor()->layers().rbegin(); L != compositor()->layers().rend(); L++)
        for (auto S = L->rbegin(); S != L->rend(); S++)
        {
            LSurface *surface { *S };

            if (surface->parent() || !surface->mapped() || !surface->toplevel() || surface == moving.surface())
                continue;

            auto *t { static_cast<ToplevelRole*>(surface->toplevel()) };

            if (t->isMinimized() || Parked(*t) || t->isFullscreen() || !static_cast<Surface*>(surface)->view.visible())
                continue;

            const SkIRect win { WindowRect(*t) };
            Group *g { GroupOf(t) };
            const SkIRect zone { g ? g->bar.rect
                                   : SkIRect::MakeXYWH(win.x(), win.y(), win.width(), t->titlebarHeight() > 0 ? t->titlebarHeight() : CsdTitlebar) };

            if (zone.contains(x, y))
            {
                // It couldn't take the size of the others
                if (!g && t->fixedSize())
                    return nullptr;

                if (titlebar)
                    *titlebar = zone;

                return t;
            }

            // Covered by this window
            if (win.contains(x, y) || (g && g->bar.rect.contains(x, y)))
                return nullptr;
        }

    return nullptr;
}

/* --------------------------------- Events --------------------------------- */

static void CancelPress() noexcept;
static Group *Known(Group *g) noexcept;
static void HideTip() noexcept;
static void RestoreGroup(Group &g, ToplevelRole *front, bool activate = true) noexcept;

// The parked windows get the size of the shown one once it has a new one, not once shown: switching
// tabs would show them at their old size until they redraw. Resized by hand, only when that ends:
// they aren't seen, no need for them to redraw at each step.
static void SyncSizes(Group &g) noexcept
{
    ToplevelRole *shown { g.shownWindow() };

    if (!shown || !shown->surface() || g.minimized || g.minimizing || g.next || shown->isFullscreen())
        return;

    // Still at an old size (e.g. just shown or snapped, or its resize just ended): once it takes the one it was given
    if (shown->resizeSession().isActive() || Tiling::Resizing(*shown) || Snapping::Resizing(*shown) || shown->serial() != shown->pendingConfiguration().serial)
        return;

    const SkIRect rect { WindowRect(*shown) };

    for (auto &member : g.members)
    {
        ToplevelRole *m { member.get() };

        if (!m || m == shown || !m->surface() || m->isFullscreen())
            continue;

        const SkISize size { std::max(1, rect.width()), std::max(1, rect.height() - m->pendingTitlebarHeight()) };

        if (m->pendingConfiguration().size != size)
            m->configureSize(size);
    }
}

// The shown window drew: a group waiting for its new size goes to its place.
static void CheckArrival(Group &g, ToplevelRole &shown) noexcept
{
    if (!g.next)
        return;

    // Resized by hand meanwhile: it's where the user wants it
    if (shown.resizeSession().isActive())
    {
        g.next.reset();
        return;
    }

    if (shown.serial() < g.next->serial)
        return;

    if (shown.windowGeometry().size() != g.next->was)
    {
        Arrive(g);
        return;
    }

    // It got the configuration, but not the size: some draw it a bit later, some can't take it
    if (!g.nextTimer.running())
    {
        Group *group { &g };
        g.nextTimer.setCallback([group](CZTimer *) {
            if (!Known(group) || !group->next)
                return;

            Arrive(*group);
            SyncSizes(*group);
        });
        g.nextTimer.start(LateSizeMs);
    }
}

void Tabs::Update(ToplevelRole &toplevel) noexcept
{
    if (Group *g { GroupOf(&toplevel) }; g && g->minimized)
        Announce(*g); // Its title may be another one

    if (Group *g { GroupOf(&toplevel) }; g && g->shownWindow() == &toplevel)
    {
        CheckArrival(*g, toplevel);
        Layout(*g);
        SyncSizes(*g);
    }
}

void Tabs::Activated(ToplevelRole *toplevel) noexcept
{
    if (!toplevel)
        return;

    Group *g { GroupOf(toplevel) };

    // Not while it waits in the dock, or as its windows come back (the one asked for is shown)
    if (!g || g->shownWindow() == toplevel || g->minimized || g->minimizing || std::chrono::steady_clock::now() < g->quietUntil)
        return;

    Show(*g, size_t(IndexOf(*g, toplevel)));
}

SkIRect Tabs::TakeOut(ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g || !toplevel.surface())
        return {};

    if (s->press.group == g)
        CancelPress();

    HideTip();
    toplevel.moveSession().stop();
    toplevel.resizeSession().stop();

    // Of a group filling the area: where that was before
    SkIRect back { Snapping::FilledFrom(toplevel) };
    ToplevelRole *shown { g->shownWindow() };

    if (shown && shown->surface())
    {
        const SkIRect rect { GroupRect(*g, *shown) };

        if (back.isEmpty())
            back = SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), std::max(1, rect.height() - toplevel.titlebarHeight()));

        toplevel.surface()->setPos(rect.topLeft());
        toplevel.desktopId = shown->desktopId;
    }

    const bool filled { Snapping::Filled(toplevel) };
    Leave(toplevel, true);

    // Not right under the bar of the group that stays there: it would look like one of its windows
    if (Known(g) && !filled)
        back.offset(SSDTheme::TitlebarHeight, SSDTheme::TitlebarHeight);

    return back;
}

void Tabs::Removed(ToplevelRole &toplevel) noexcept
{
    if (s && s->press.group && s->press.group == GroupOf(&toplevel))
        CancelPress();

    HideTip();

    Leave(toplevel, false);
}

void Tabs::SettingsChanged() noexcept
{
    if (!s || Snapping::TabsEnabled())
        return;

    CancelPress();
    HideTip();

    // Those waiting in the dock come back first
    for (size_t i = 0; i < s->groups.size(); i++)
        if (s->groups[i]->minimized || s->groups[i]->minimizing)
            RestoreGroup(*s->groups[i], nullptr);

    while (!s->groups.empty())
        Dissolve(*s->groups.back());
}

// Popups (menus, tooltips) are above everything of ours (see Scene)
static bool OverPopup(SkIPoint p) noexcept
{
    const LSurface *surface { seat()->surfaceAt(p) };
    return surface && (surface->popup() || surface->isSubchildOf(LSurface::Popup));
}

// The part of @p g's bar at a point of it.
static Press PartAt(Group &g, SkIPoint p) noexcept
{
    Press press;
    press.group = &g;
    const Int32 bx { p.x() - g.bar.rect.x() }, by { p.y() - g.bar.rect.y() };
    const SkIRect buttons { ButtonsRect() };

    if (buttons.contains(bx, by))
    {
        if (bx < buttons.left() + AKTheme::WindowButtonSize.width())
            press.part = Press::Close;
        else if (bx >= buttons.right() - AKTheme::WindowButtonSize.width())
            press.part = Press::Minimize;
        else
            press.part = Press::ButtonsPart;
    }
    else if (by >= Inset && bx >= g.bar.x0 && bx < g.bar.rect.width() - Inset)
    {
        press.part = Press::TabPart;
        press.tab = std::clamp(Int32((bx - g.bar.x0) / g.bar.tabW), 0, Int32(g.members.size()) - 1);
    }
    else
        press.part = Press::BarPart;

    return press;
}

// Walks a window tree top-down (its child windows above it, see SSD::HitAt()). Returns true once
// decided: @p press set (its bar), or empty (@p owner, which has the surface at the point, or a
// window's decorations are there).
static bool HitTree(LSurface *root, const LSurface *owner, SkIPoint p, Press &press) noexcept
{
    if (!root->mapped())
        return false;

    if (auto *t { static_cast<ToplevelRole*>(root->toplevel()) })
    {
        if (t->putAway())
            return false;

        const auto &children { t->childToplevels() };

        for (auto it = children.rbegin(); it != children.rend(); it++)
            if (HitTree((*it)->surface(), owner, p, press))
                return true;

        if (!Tabs::Parked(*t) && static_cast<Surface*>(root)->view.visible())
        {
            if (Group *g { GroupOf(t) }; g && g->bar.root.visible() && g->bar.rect.contains(p.x(), p.y()))
            {
                press = PartAt(*g, p);
                return true;
            }

            if (WindowRect(*t).contains(p.x(), p.y()))
                return true;
        }
    }

    return owner == root;
}

// What of a bar is at a point: the topmost surface, window or bar there wins.
static Press HitAt(SkIPoint p) noexcept
{
    Press press;

    // Exposé and Show Desktop show the windows elsewhere
    if (!s || s->groups.empty() || Expose::Active() || ShowDesktop::Active() || OverPopup(p))
        return press;

    const LSurface *owner { seat()->surfaceAt(p) };

    while (owner && owner->subsurface() && owner->parent())
        owner = owner->parent();

    for (auto L = compositor()->layers().rbegin(); L != compositor()->layers().rend(); L++)
        for (auto S = L->rbegin(); S != L->rend(); S++)
            if (!(*S)->parent() && HitTree(*S, owner, p, press))
                return press;

    return press;
}


/* ----------------------------- Minimised groups ----------------------------- */

// Tells the dock what the minimised group has, if it changed (or @p again: the dock just started).
static void Announce(Group &g, bool again) noexcept
{
    if (!g.minimized)
        return;

    std::vector<ShellBus::TabWindow> windows;
    std::string has;
    UInt32 shown { 0 };

    for (auto &m : g.members)
    {
        if (!m.get())
            continue;

        if (m.get() == g.shownWindow())
            shown = UInt32(windows.size());

        windows.push_back({ m.get()->appId(), m.get()->title() });
        has += windows.back().appId + '\t' + windows.back().title + '\n';
    }

    has += std::to_string(shown);

    if (windows.empty() || (has == g.announced && !again))
        return;

    g.announced = has;
    ShellBus::EmitTabGroupMinimized(g.id, windows, shown);
}

void Tabs::AnnounceMinimized() noexcept
{
    if (s)
        for (auto &g : s->groups)
            Announce(*g, true);
}

static Group *MinimizedById(UInt32 id) noexcept
{
    if (s)
        for (auto &g : s->groups)
            if (g->id == id && g->minimized)
                return g.get();

    return nullptr;
}

void Tabs::SetDockRect(UInt32 id, const SkIRect &rect) noexcept
{
    if (Group *g { MinimizedById(id) })
        g->dockRect = rect;
}

SkIRect Tabs::DockRect(const ToplevelRole &toplevel) noexcept
{
    const Group *g { GroupOf(&toplevel) };
    return g ? g->dockRect : SkIRect {};
}

static Group *Known(Group *g) noexcept
{
    if (s)
        for (auto &k : s->groups)
            if (k.get() == g)
                return g;

    return nullptr;
}

// Its windows are all put away, and the group waits in the dock.
static void FinishMinimize(Group &g) noexcept;

static void MinimizeGroup(Group &g) noexcept
{
    if (g.minimized || g.minimizing)
        return;

    // Like any window: not while fullscreen (see ToplevelRole::setMinimizedRequest())
    for (auto &m : g.members)
        if (m.get() && m.get()->pendingConfiguration().windowState.has(CZWinFullscreen))
            return;

    g.minimizing = true;

    // Not from within the event asking for it
    Group *group { &g };
    CZTimer::OneShot(0, [group](CZTimer*) {
        if (Group *g { Known(group) }; g && g->minimizing)
            FinishMinimize(*g);
    });
}

// The group was minimised or restored: what depends on which windows are seen follows.
static void WindowsChanged(Group &g) noexcept
{
    // Handled one by one: a group may change meanwhile
    std::vector<CZWeak<ToplevelRole>> members { g.members };

    for (auto &m : members)
        if (m.get())
            SyncFamily(*m.get());

    for (auto &m : members)
        if (m.get() && m.get()->surface())
        {
            Workspaces::Sync(*m.get());
            Tiling::Check(*m.get()); // Away: its tile goes to the others. Back: it gets one again
        }

    Expose::WindowsChanged();
    TopbarAutoHide::UpdateAll();
}

static bool InFamily(const LSurface *surface, const Group &g) noexcept
{
    for (; surface; surface = surface->parent())
        for (auto &m : g.members)
            if (m.get() && m.get()->surface() == surface)
                return true;

    return false;
}

// Its windows aren't minimised themselves: parked and hidden while the group is. The shown one stays
// activated if it was, like any minimised window (see ToplevelRole::minimizedChanged()).
static void FinishMinimize(Group &g) noexcept
{
    g.minimizing = false;
    g.dockRect = {};

    for (auto &m : g.members)
        if (m.get())
        {
            m.get()->moveSession().stop();
            m.get()->resizeSession().stop();
        }

    // From where it is, before it's parked
    if (ToplevelRole *shown { g.shownWindow() }; shown && shown->surface() && shown->surface()->mapped() && !Expose::Active())
        MinimizeAnimation::Start(*shown, true);

    g.minimized = true;

    if (InFamily(seat()->pointer()->focus(), g))
        seat()->pointer()->setFocus(nullptr);

    if (InFamily(seat()->keyboard()->focus(), g))
        seat()->keyboard()->setFocus(nullptr);

    Announce(g);
    WindowsChanged(g);
}

// Its windows come back where they were, @p front shown (the shown one if nullptr).
// @p activate: and it's the active one (otherwise only raised).
static void RestoreGroup(Group &g, ToplevelRole *front, bool activate) noexcept
{
    const bool away { g.minimized };
    g.minimized = false;
    g.minimizing = false;

    if (!g.announced.empty())
    {
        g.announced.clear();
        ShellBus::EmitTabGroupMinimized(g.id, {}, 0);
    }

    g.quietUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);

    ToplevelRole *was { g.shownWindow() };
    const Int32 index { front ? IndexOf(g, front) : -1 };

    if (index >= 0 && size_t(index) != g.shown)
    {
        if (was && was->surface() && front->surface())
        {
            Place(*front, GroupRect(g, *was));
            g.next.reset();
            front->desktopId = was->desktopId;
        }

        g.shown = size_t(index);

        if (was)
            Snapping::TakesPlace(*was, *front);
    }

    const CZWeak<ToplevelRole> shown { g.shownWindow() };

    // Hidden until it lands (see MinimizeAnimation::HidesSurface())
    if (away && shown.get() && shown.get()->surface() && shown.get()->surface()->mapped() && !Expose::Active())
        MinimizeAnimation::Start(*shown.get(), false);

    WindowsChanged(g);
    Layout(g);
    SyncSizes(g); // It may have changed meanwhile

    if (!shown.get() || !shown.get()->surface())
        return;

    ShowDesktop::WindowActivated(shown.get()); // The windows moved aside come back

    if (activate)
        Raise(*shown.get());
    else
        shown.get()->surface()->raise();

    // It may still be the active one, then nothing else brings these back
    Workspaces::Reveal(*shown.get());

    if (activate && !seat()->keyboard()->focus())
        seat()->keyboard()->setFocus(shown.get()->surface());
}

bool Tabs::Minimize(ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g)
        return false;

    MinimizeGroup(*g);
    return true;
}

void Tabs::RestoreById(UInt32 id, Int32 window) noexcept
{
    if (Group *g { MinimizedById(id) })
    {
        // As announced: those still there
        ToplevelRole *front { nullptr };

        for (auto &m : g->members)
            if (m.get() && window-- == 0)
                front = m.get();

        RestoreGroup(*g, front, true);
    }
}

void Tabs::CloseById(UInt32 id) noexcept
{
    Group *g { MinimizedById(id) };

    if (!g)
        return;

    const std::vector<CZWeak<ToplevelRole>> members { g->members };

    for (auto &m : members)
        if (m.get())
            m.get()->close();
}

bool Tabs::Restore(ToplevelRole &toplevel, bool activate) noexcept
{
    Group *g { MinimizedGroupOf(toplevel.surface()) };

    if (!g)
        return false;

    // The window itself, or the one it's a dialog of
    ToplevelRole *front { nullptr };

    for (const LSurface *surface { toplevel.surface() }; surface && !front; surface = surface->parent())
        for (auto &m : g->members)
            if (m.get() && m.get()->surface() == surface)
                front = m.get();

    RestoreGroup(*g, front, activate);
    return true;
}

bool Tabs::MinimizedChanged(ToplevelRole &toplevel) noexcept
{
    if (s && s->busy)
        return true;

    Group *g { GroupOf(&toplevel) };

    // The last one of a minimised group: minimised on its own (see Leave())
    if (!g || g->minimized || !toplevel.isMinimized())
        return false;

    s->busy = true;
    toplevel.setMinimized(false);
    s->busy = false;
    MinimizeGroup(*g);
    return true;
}

/* ------------------------------ Dragging a tab ------------------------------ */

static void SlideStep(CZAnimation *slide) noexcept
{
    if (!s || !s->press.dragging || !Known(s->press.group))
        return;

    Group &g { *s->press.group };
    const Float32 v { Float32(slide->value()) };

    for (size_t i = 0; i < g.bar.tabs.size(); i++)
    {
        if (Int32(i) == s->press.tab)
            continue;

        Tab &tab { *g.bar.tabs[i] };
        tab.x = tab.from + (tab.to - tab.from) * v;
        tab.box.layout().setPosition(YGEdgeLeft, std::round(tab.x));
    }

    g.bar.root.repaint();
}

// The dragged tab under the pointer, the others aside of where it would land.
static void ArrangeDrag(Group &g, bool slide) noexcept
{
    Press &press { s->press };
    Bar &bar { g.bar };
    const Int32 n { Int32(bar.tabs.size()) };

    if (press.tab < 0 || press.tab >= n)
        return;

    const Float32 x { std::clamp(Float32(cursor()->pos().x()) - bar.rect.x() - press.grabDx, Float32(bar.x0), bar.x0 + bar.tabW * (n - 1)) };
    const Int32 target { std::clamp(Int32(std::lround((x - bar.x0) / bar.tabW)), 0, n - 1) };
    Tab &mine { *bar.tabs[size_t(press.tab)] };
    mine.x = x;
    mine.box.layout().setPosition(YGEdgeLeft, std::round(x));
    mine.back.setBackgroundColor(ShownTab);
    mine.line.setColor(CZAdaptiveColor(SK_ColorTRANSPARENT));
    bool moved { false };

    for (Int32 i = 0; i < n; i++)
    {
        if (i == press.tab)
            continue;

        Int32 slot { i < press.tab ? i : i - 1 };

        if (slot >= target)
            slot++;

        Tab &tab { *bar.tabs[size_t(i)] };
        const Float32 to { std::round(bar.x0 + bar.tabW * slot) };

        if (!slide)
        {
            tab.x = tab.from = tab.to = to;
            tab.box.layout().setPosition(YGEdgeLeft, to);
        }
        else if (tab.to != to)
        {
            tab.to = to;
            moved = true;
        }
    }

    if (moved)
    {
        for (auto &tab : bar.tabs)
            tab->from = tab->x;

        s->slide.reset();
        s->slide.start();
    }

    press.target = target;

    // Where it lands
    const Int32 px { Int32(std::lround(bar.x0 + bar.tabW * target)) };
    bar.place.layout().setPosition(YGEdgeLeft, px);
    bar.place.layout().setPosition(YGEdgeTop, Inset);
    bar.place.layout().setWidth(Int32(std::lround(bar.x0 + bar.tabW * (target + 1))) - px);
    bar.place.layout().setHeight(TabHeight);
    bar.place.setVisible(true);
    bar.root.repaint();
}

static void DropTab(Group &g, Int32 from, Int32 to) noexcept
{
    s->slide.pause();

    if (from != to && from >= 0 && to >= 0 && size_t(from) < g.members.size() && size_t(to) < g.members.size())
    {
        ToplevelRole *shown { g.shownWindow() };
        auto member { g.members[size_t(from)] };
        g.members.erase(g.members.begin() + from);
        g.members.insert(g.members.begin() + to, member);

        if (const Int32 index { IndexOf(g, shown) }; index >= 0)
            g.shown = size_t(index);
    }

    Layout(g);
}

static void CancelPress() noexcept
{
    if (!s)
        return;

    Group *g { s->press.dragging ? Known(s->press.group) : nullptr };
    s->slide.pause();
    s->press = {};

    if (g)
        Layout(*g);
}

/* ------------------------------- A whole title ------------------------------- */

static void HideTip() noexcept
{
    if (!s)
        return;

    s->tipTimer.stop();
    s->hoverGroup = nullptr;
    s->hoverTab = -1;

    if (s->tip)
    {
        s->tip.reset();

        for (LOutput *output : compositor()->outputs())
            output->repaint();
    }
}

// The pointer rested on a tab: its title whole, under it, if it's cut there.
static void ShowTip() noexcept
{
    Group *g { s ? Known(s->hoverGroup) : nullptr };

    if (!g || s->press.group || s->hoverTab < 0 || size_t(s->hoverTab) >= g->bar.tabs.size() || !g->bar.root.visible())
        return;

    const Tab &tab { *g->bar.tabs[size_t(s->hoverTab)] };
    const std::string &title { tab.title.text() };
    size_t letters { 0 };

    for (const char c : title)
        if ((c & 0xC0) != 0x80)
            letters++;

    // As wide as its letters go on average: no need when it surely fits
    const Float32 room { g->bar.tabW - (TabPadding + IconSize + 8) - TabPadding };

    if (letters * TitleSize * 0.52f <= room)
        return;

    s->tip = std::make_unique<Tip>();
    Tip &tip { *s->tip };
    tip.back.setPassive();
    tip.back.layout().setPositionType(YGPositionTypeAbsolute);
    tip.back.layout().setPosition(YGEdgeLeft, g->bar.rect.x() + std::round(tab.x));
    tip.back.layout().setPosition(YGEdgeTop, g->bar.rect.bottom() + 4);
    tip.back.layout().setPadding(YGEdgeHorizontal, 8.f);
    tip.back.layout().setPadding(YGEdgeVertical, 4.f);
    tip.text.setPassive();
    tip.text.setFontSize(12);
    tip.text.setTextColor(CZAdaptiveColor(0xFFFFFFFF, 0xFFFFFFFF));
    tip.text.setText(title);
    tip.back.setParent(&GetScene()->notifications);
    tip.back.repaint();
}

static void HoverButtons(Group *g) noexcept
{
    if (s->hoverButtons == g)
        return;

    Group *was { Known(s->hoverButtons) };
    s->hoverButtons = g;

    for (Group *group : { was, g })
        if (group)
            UpdateButtons(*group);
}

// The pointer over the buttons and the tabs, nothing pressed.
static void Hover(SkIPoint p) noexcept
{
    const Press hit { HitAt(p) };
    HoverButtons(hit.part == Press::Close || hit.part == Press::Minimize || hit.part == Press::ButtonsPart ? hit.group : nullptr);

    if (hit.part != Press::TabPart)
    {
        if (s->hoverGroup || s->tip)
            HideTip();

        return;
    }

    if (hit.group == s->hoverGroup && hit.tab == s->hoverTab)
        return;

    HideTip();
    s->hoverGroup = hit.group;
    s->hoverTab = hit.tab;
    s->tipTimer.setCallback([](CZTimer*) { ShowTip(); });
    s->tipTimer.start(TipMs);
}

static void StartMove(ToplevelRole &t, const CZEvent &event) noexcept
{
    const SkIPoint pos { Int32(cursor()->pos().x()), Int32(cursor()->pos().y()) };

    if (t.moveSession().start(event, pos))
        if (LOutput *output { cursor()->output() })
            t.moveSession().setConstraints({ CZEdgeDisabled, output->pos().y() + output->availableGeometry().y(), CZEdgeDisabled, CZEdgeDisabled });
}

bool Tabs::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    if (!s || e.button != BTN_LEFT)
        return false;

    const SkIPoint p { SkIPoint::Make(Int32(cursor()->pos().x()), Int32(cursor()->pos().y())) };

    if (e.pressed)
    {
        HideTip();
        Press hit { HitAt(p) };

        if (!hit.group)
            return false;

        hit.at = cursor()->pos();
        hit.event = e.copy();
        s->press = hit;

        // The bar itself moves the shown window (the group with it)
        if (hit.part == Press::BarPart)
        {
            s->press = {};

            if (ToplevelRole *shown { hit.group->shownWindow() })
            {
                Raise(*shown);
                StartMove(*shown, e);
            }
        }
        else
            UpdateButtons(*hit.group);

        return true;
    }

    Press press { s->press };
    s->press = {};

    if (!Known(press.group))
        return false;

    Group &g { *press.group };
    UpdateButtons(g);

    // A tab let go where it was dragged to
    if (press.dragging)
    {
        DropTab(g, press.tab, press.target);
        return true;
    }

    // A click
    const Press now { HitAt(p) };
    ToplevelRole *shown { g.shownWindow() };

    if (now.group == &g && now.part == press.part && shown)
    {
        if (press.part == Press::TabPart)
            Show(g, size_t(press.tab));
        else if (press.part == Press::Close)
            shown->close();
        else if (press.part == Press::Minimize)
            MinimizeGroup(g);
    }

    return true;
}

void Tabs::PointerMoved() noexcept
{
    if (!s || s->groups.empty())
        return;

    const SkPoint pos { cursor()->pos() };

    if (!s->press.group)
    {
        Hover(SkIPoint::Make(Int32(pos.x()), Int32(pos.y())));
        return;
    }

    // A button held down looks pressed only while the pointer is on it
    if (s->press.part == Press::Close || s->press.part == Press::Minimize)
    {
        const Press hit { HitAt(SkIPoint::Make(Int32(pos.x()), Int32(pos.y()))) };
        const bool inside { hit.group == s->press.group && hit.part == s->press.part };

        if (Group *g { Known(s->press.group) }; g && inside != s->press.inside)
        {
            s->press.inside = inside;
            UpdateButtons(*g);
        }

        return;
    }

    if (s->press.part != Press::TabPart || !s->press.event || !Known(s->press.group))
        return;

    Group &g { *s->press.group };

    if (size_t(s->press.tab) >= g.members.size())
    {
        CancelPress();
        return;
    }

    // Picked up once moved far enough: until then it's still a click
    if (!s->press.dragging)
    {
        const SkPoint d { pos - s->press.at };

        if (std::abs(d.x()) < DragStart && std::abs(d.y()) < DragStart)
            return;

        s->press.dragging = true;
        s->press.grabDx = s->press.at.x() - g.bar.rect.x() - g.bar.tabs[size_t(s->press.tab)]->x;
    }

    // Along the bar: the others make room where it would land
    if (pos.y() >= g.bar.rect.top() - PullOut && pos.y() < g.bar.rect.bottom() + PullOut)
    {
        ArrangeDrag(g, true);
        return;
    }

    // Out of the bar: its window leaves the group, under the pointer, still moving
    ToplevelRole *t { g.members[size_t(s->press.tab)].get() };
    const auto event { s->press.event };
    s->slide.pause();
    s->press = {};

    if (!t || !t->surface())
    {
        Layout(g);
        return;
    }

    ToplevelRole *shown { g.shownWindow() };
    const SkIRect place { shown ? WindowRect(*shown) : WindowRect(*t) };
    const SkIRect back { Snapping::FilledFrom(*t) };
    Leave(*t, true);

    Int32 w { place.width() };

    // Of a group filling the area: it gets the size that had before
    if (!back.isEmpty())
    {
        w = back.width();
        t->configureSize(back.size());
    }

    t->surface()->setPos(SkIPoint::Make(Int32(pos.x()) - w / 2, Int32(pos.y()) - 14));
    Repaint(*t);
    Raise(*t);
    StartMove(*t, *event);
}

void Tabs::Clear() noexcept
{
    s.reset();
}
