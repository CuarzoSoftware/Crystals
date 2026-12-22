#include <Core/Tabs.h>
#include <Core/Crystals.h>
#include <Core/Snapping.h>
#include <Decorations/SSDTheme.h>
#include <Roles/Surface.h>
#include <Roles/ToplevelRole.h>
#include <Seat/Output.h>
#include <Louvre/Louvre.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LToplevelMoveSession.h>
#include <Louvre/Seat/LSeat.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKImage.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKSolidColor.h>
#include <AK/Nodes/AKText.h>
#include <CZ/AssetBroker/ABCore.h>
#include <CZ/AssetBroker/ABIconKey.h>
#include <CZ/Core/CZWeak.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

// The bar (logical px), as on the design board (Window tabs, approved 2026-12-22).
static constexpr Int32 BarH { 34 };        // Inset + tab
static constexpr Int32 TopGap { 6 };            // Under the menu bar, when snapped at the top
static constexpr Int32 Inset { 6 };             // Top, left and right, around the tabs
static constexpr Int32 TabHeight { BarH - Inset };
static constexpr Int32 CornerRadius { 18 };     // The bar's top corners
static constexpr Int32 ShoulderRadius { 18 };   // Where it meets a neighbour
static constexpr Int32 ShownRadius { CornerRadius - Inset }; // The shown tab's top corners, concentric
static constexpr Int32 TabPadding { 10 };
static constexpr Int32 IconSize { 20 };           // The dock's
static constexpr Int32 TitleSize { 13 };          // The menu bar's text size
static constexpr Int32 DotSize { 10 };
static constexpr Int32 ControlsWidth { 30 };    // Close, TabPadding on each side of it
static constexpr Int32 DragOut { 6 };           // A press on a tab becomes a drag this far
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
static const CZAdaptiveColor Red        { 0xFFFF5F57, 0xFFFF5F57 };

namespace
{
struct Tab
{
    Tab(AKNode *parent) noexcept : box(YGFlexDirectionRow, false, parent) {}
    AKContainer box;
    AKRoundSolidColor back { CZAdaptiveColor(SK_ColorTRANSPARENT), CZBorderRadius::MakeTB(ShownRadius, 0), &box };
    AKImage icon { &box };
    AKText title { "", &box };
    AKSolidColor line { CZAdaptiveColor(SK_ColorTRANSPARENT), &box };
};

struct Bar
{
    AKContainer root;
    AKBackgroundBlurEffect blur { &root };   // The menu bar's material, clipped to the bar's shape
    std::vector<std::unique_ptr<Tab>> tabs;
    AKRoundSolidColor close { Red, CZBorderRadius(DotSize / 2), &root };
    SkIRect rect {};            // Global, as last laid out
    Int32 left { 0 }, right { 0 }; // The body, inside the shoulders (bar coordinates)
};

struct Group
{
    std::vector<CZWeak<ToplevelRole>> members;
    size_t shown { 0 };
    Int32 space { BarH };  // Above the windows: the bar, and the gap under the menu bar if any
    Bar bar;

    ToplevelRole *shownWindow() const noexcept { return shown < members.size() ? members[shown].get() : nullptr; }
};

struct Press
{
    Group *group { nullptr };
    Int32 tab { -1 };           // -1: the bar itself
    enum Part { None, TabPart, Close, BarPart } part { None };
    SkPoint at {};
    std::shared_ptr<CZEvent> event;
};

struct State
{
    std::vector<std::unique_ptr<Group>> groups;
    Press press;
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

static void Raise(ToplevelRole &t) noexcept
{
    t.activateRequest();

    if (t.surface())
        t.surface()->raise();
}

/* --------------------------------- The bar --------------------------------- */

static SkPath Shape(Int32 width, bool leftShoulder, bool rightShoulder, bool leftRound, bool rightRound) noexcept
{
    const Int32 h { BarH };
    const Int32 ls { leftShoulder ? ShoulderRadius : 0 }, rs { rightShoulder ? ShoulderRadius : 0 };
    const Int32 x0 { ls }, x1 { width - rs };
    SkPath p;
    p.moveTo(0, h);

    if (leftShoulder)
    {
        p.arcTo(ShoulderRadius, ShoulderRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCCW, x0, h - ShoulderRadius);
        p.lineTo(x0, CornerRadius);
        p.arcTo(CornerRadius, CornerRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCW, x0 + CornerRadius, 0);
    }
    else if (leftRound)
    {
        p.lineTo(0, CornerRadius);
        p.arcTo(CornerRadius, CornerRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCW, CornerRadius, 0);
    }
    else
        p.lineTo(0, 0);

    if (rightShoulder)
    {
        p.lineTo(x1 - CornerRadius, 0);
        p.arcTo(CornerRadius, CornerRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCW, x1, CornerRadius);
        p.lineTo(x1, h - ShoulderRadius);
        p.arcTo(ShoulderRadius, ShoulderRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCCW, width, h);
    }
    else if (rightRound)
    {
        p.lineTo(width - CornerRadius, 0);
        p.arcTo(CornerRadius, CornerRadius, 0, SkPath::kSmall_ArcSize, SkPathDirection::kCW, width, CornerRadius);
        p.lineTo(width, h);
    }
    else
    {
        p.lineTo(width, 0);
        p.lineTo(width, h);
    }

    p.close();
    return p;
}

static std::shared_ptr<RImage> IconOf(ToplevelRole &t) noexcept
{
    LOutput *output { cursor()->output() };
    const Int32 scale { std::max(1, Int32(std::ceil(output ? output->scale() : 1.f))) };
    const ABIconKey key { ABIconKey::App(t.appId(), IconSize, scale) }; // As the dock shows it
    return GetCompositor()->assetBroker->icon(key, { IconSize * scale, IconSize * scale });
}

static void Layout(Group &g) noexcept
{
    ToplevelRole *shown { g.shownWindow() };
    Bar &bar { g.bar };

    if (!shown || !shown->surface() || shown->isMaximized() || shown->isFullscreen() || shown->isMinimized())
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
        bar.close.layout().setPositionType(YGPositionTypeAbsolute);
        bar.root.insertBefore(&view.popups);
    }

    const SkIRect win { WindowRect(*shown) };
    const Int32 width { win.width() };
    bar.rect = SkIRect::MakeXYWH(win.x(), win.y() - BarH, width, BarH);

    // Snapped at the top of the screen: a shoulder and a round corner on both sides, at the
    // screen's edges too (the same look left and right). Elsewhere: round top corners, no shoulders.
    const bool atTop { g.space > BarH };
    const bool ls { atTop }, rs { atTop };
    bar.left = ls ? ShoulderRadius : 0;
    bar.right = width - (rs ? ShoulderRadius : 0);

    bar.blur.setPathClip(Shape(width, ls, rs, !atTop, !atTop));
    bar.blur.setColorScheme(GetCompositor()->colorScheme());

    // Bar coordinates: the window's top-left in its view is its window geometry's, above the title bar
    const SkIRect wg { shown->windowGeometry() };
    bar.root.layout().setPosition(YGEdgeLeft, wg.x());
    bar.root.layout().setPosition(YGEdgeTop, wg.y() - shown->titlebarHeight() - BarH);
    bar.root.layout().setWidth(width);
    bar.root.layout().setHeight(BarH);

    // The tabs share the body less the insets and the controls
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

    const Int32 x0 { bar.left + Inset };
    const Float32 tabW { std::max(1.f, Float32(bar.right - Inset - ControlsWidth - x0) / Float32(g.members.size())) };

    for (size_t i = 0; i < g.members.size(); i++)
    {
        ToplevelRole *m { g.members[i].get() };
        Tab &tab { *bar.tabs[i] };
        const bool on { i == g.shown };
        const Int32 x { Int32(std::lround(x0 + tabW * i)) }, w { Int32(std::lround(x0 + tabW * (i + 1))) - x };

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
        tab.title.layout().setWidth(std::max(1, w - (TabPadding + IconSize + 8) - TabPadding));

        // A thin line before a tab, unless it or the one before is the shown one
        const bool line { i > 0 && !on && i - 1 != g.shown };
        tab.line.setColor(line ? TabLine : CZAdaptiveColor(SK_ColorTRANSPARENT));
        tab.line.layout().setPosition(YGEdgeLeft, 0.f);
        tab.line.layout().setPosition(YGEdgeTop, 8.f);
        tab.line.layout().setWidth(1.f);
        tab.line.layout().setHeight(TabHeight - 16);
    }

    // Close, TabPadding from the end
    const Int32 dotsY { Inset + (TabHeight - DotSize) / 2 };
    const Int32 closeX { bar.right - Inset - TabPadding - DotSize };
    bar.close.layout().setPosition(YGEdgeLeft, closeX);
    bar.close.layout().setPosition(YGEdgeTop, dotsY);
    bar.close.layout().setWidth(DotSize);
    bar.close.layout().setHeight(DotSize);

    bar.root.setVisible(true);
    surface->repaintOutputs();
}

/* --------------------------------- Groups --------------------------------- */

static void Show(Group &g, size_t index, const SkIRect *place = nullptr) noexcept
{
    if (index >= g.members.size())
        return;

    ToplevelRole *was { g.shownWindow() };
    ToplevelRole *now { g.members[index].get() };

    if (!now)
        return;

    if (was && was != now && was->surface() && now->surface())
    {
        // At the same place and size
        // At the same place and size (given when the shown one was just configured: its size is still the old one)
        Place(*now, place ? *place : WindowRect(*was));
        now->desktopId = was->desktopId;
    }

    g.shown = index;

    for (auto &m : g.members)
        if (m.get())
            Repaint(*m.get());

    Raise(*now);
    Layout(g);
}

// One window left (or none): the group comes apart, the window takes the whole place again.
static void Dissolve(Group &g) noexcept
{
    ToplevelRole *shown { g.shownWindow() };
    const Int32 space { g.space };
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

    if (shown && shown->surface() && !shown->isMaximized() && !shown->isFullscreen())
    {
        const SkIRect rect { WindowRect(*shown) };
        whole = SkIRect::MakeXYWH(rect.x(), rect.y() - space, rect.width(), rect.height() + space - shown->titlebarHeight());
    }

    for (ToplevelRole *m : members)
    {
        if (!whole.isEmpty() && m->surface() && !m->isMaximized() && !m->isFullscreen())
            Place(*m, SkIRect::MakeXYWH(whole.x(), whole.y(), whole.width(), whole.height() + m->pendingTitlebarHeight()));

        Repaint(*m);
    }

    if (shown)
        Raise(*shown);
}

static void Leave(ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };

    if (!g)
        return;

    const Int32 index { IndexOf(*g, &toplevel) };
    const bool wasShown { size_t(index) == g->shown };
    const SkIRect rect { WindowRect(toplevel) };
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
            Place(left, SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), rect.height() - toplevel.titlebarHeight() + left.pendingTitlebarHeight()));
        }
        else if (!g->members.empty())
            g->shown = 0;

        Repaint(toplevel);
        Dissolve(*g);
        return;
    }

    if (wasShown)
    {
        // The neighbour takes its place
        g->shown = std::min(size_t(index), g->members.size() - 1);
        ToplevelRole *now { g->shownWindow() };

        if (now && now->surface())
        {
            Place(*now, SkIRect::MakeXYWH(rect.x(), rect.y(), rect.width(), rect.height() - toplevel.titlebarHeight() + now->pendingTitlebarHeight()));
            Repaint(*now);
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
        Leave(window);

    Group *g { GroupOf(&target) };
    SkIRect place {};
    bool made { false };

    if (!g)
    {
        // A maximized target keeps its place, free
        if (target.isMaximized())
            target.unmaximizeInPlace();

        // A new group: the bar takes the top of the target's place
        auto &fresh { St().groups.emplace_back(std::make_unique<Group>()) };
        g = fresh.get();
        g->members.emplace_back(&target);
        g->shown = 0;

        const SkIRect rect { WindowRect(target) };
        const SkIRect area { Area(OutputOfRect(rect)) };
        g->space = rect.top() <= area.top() ? BarH + TopGap : BarH;
        const Int32 down { rect.top() <= area.top() ? g->space : (rect.top() - BarH < area.top() ? area.top() + BarH - rect.top() : 0) };

        // Off the top of the screen it couldn't be grabbed: then the window gives up the room
        place = SkIRect::MakeXYWH(rect.x(), rect.y() + down, rect.width(), rect.height() - down);
        made = true;

        if (down > 0)
            Place(target, place);
    }

    window.desktopId = target.desktopId;
    g->members.emplace_back(&window);
    Show(*g, g->members.size() - 1, made ? &place : nullptr);
}

/* --------------------------------- Queries --------------------------------- */

bool Tabs::Grouped(const ToplevelRole &toplevel) noexcept
{
    return GroupOf(&toplevel) != nullptr;
}

bool Tabs::Parked(const ToplevelRole &toplevel) noexcept
{
    Group *g { GroupOf(&toplevel) };
    return g && g->shownWindow() != &toplevel;
}

SkIPoint Tabs::ParkOffset(const LSurface *surface) noexcept
{
    if (!s || !surface || !surface->toplevel())
        return {};

    return Parked(*static_cast<const ToplevelRole*>(surface->toplevel())) ? SkIPoint::Make(0, ParkY) : SkIPoint {};
}

Int32 Tabs::BarHeight() noexcept
{
    return BarH;
}

Int32 Tabs::BarSpace(const SkIRect &rect, LOutput *output) noexcept
{
    return rect.top() <= Area(output).top() ? BarH + TopGap : BarH;
}

void Tabs::SetBarSpace(ToplevelRole &toplevel, Int32 space) noexcept
{
    if (Group *g { GroupOf(&toplevel) })
    {
        g->space = space;
        Layout(*g);
    }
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

void Tabs::Update(ToplevelRole &toplevel) noexcept
{
    if (Group *g { GroupOf(&toplevel) }; g && g->shownWindow() == &toplevel)
        Layout(*g);
}

void Tabs::Activated(ToplevelRole *toplevel) noexcept
{
    if (!toplevel)
        return;

    if (Group *g { GroupOf(toplevel) }; g && g->shownWindow() != toplevel)
        Show(*g, size_t(IndexOf(*g, toplevel)));
}

void Tabs::Removed(ToplevelRole &toplevel) noexcept
{
    if (s && s->press.group == GroupOf(&toplevel))
        s->press = {};

    Leave(toplevel);
}

void Tabs::SettingsChanged() noexcept
{
    if (!s || Snapping::TabsEnabled())
        return;

    s->press = {};

    while (!s->groups.empty())
        Dissolve(*s->groups.back());
}

// What of a bar is at a point: the topmost window or bar there wins.
static Press HitAt(SkIPoint p) noexcept
{
    if (!s || s->groups.empty())
        return {};

    for (auto L = compositor()->layers().rbegin(); L != compositor()->layers().rend(); L++)
        for (auto S = L->rbegin(); S != L->rend(); S++)
        {
            LSurface *surface { *S };

            if (surface->parent() || !surface->mapped() || !surface->toplevel() || !static_cast<Surface*>(surface)->view.visible())
                continue;

            auto *t { static_cast<ToplevelRole*>(surface->toplevel()) };

            if (Tabs::Parked(*t))
                continue;

            if (Group *g { GroupOf(t) }; g && g->bar.root.visible() && g->bar.rect.contains(p.x(), p.y()))
            {
                Press press;
                press.group = g;
                const Int32 bx { p.x() - g->bar.rect.x() }, by { p.y() - g->bar.rect.y() };
                const Int32 closeX { g->bar.right - Inset - TabPadding - DotSize };
                const Int32 dotsY { Inset + (TabHeight - DotSize) / 2 };
                const auto nearDot = [&](Int32 dx) { return std::abs(bx - (dx + DotSize / 2)) <= DotSize / 2 + 3 && std::abs(by - (dotsY + DotSize / 2)) <= DotSize / 2 + 3; };

                if (nearDot(closeX))
                    press.part = Press::Close;
                else if (by >= Inset && bx >= g->bar.left + Inset && bx < g->bar.right - Inset - ControlsWidth)
                {
                    const Float32 tabW { Float32(g->bar.right - Inset - ControlsWidth - (g->bar.left + Inset)) / Float32(g->members.size()) };
                    press.part = Press::TabPart;
                    press.tab = std::clamp(Int32((bx - g->bar.left - Inset) / tabW), 0, Int32(g->members.size()) - 1);
                }
                else
                    press.part = Press::BarPart;

                return press;
            }

            if (WindowRect(*t).contains(p.x(), p.y()))
                return {};
        }

    return {};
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

    if (e.pressed)
    {
        Press hit { HitAt(SkIPoint::Make(Int32(cursor()->pos().x()), Int32(cursor()->pos().y()))) };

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

        return true;
    }

    // A click (released without dragging out)
    Press press { s->press };
    s->press = {};

    if (!press.group)
        return false;

    const Press now { HitAt(SkIPoint::Make(Int32(cursor()->pos().x()), Int32(cursor()->pos().y()))) };
    ToplevelRole *shown { press.group->shownWindow() };

    if (now.group == press.group && now.part == press.part && shown)
    {
        if (press.part == Press::TabPart)
            Show(*press.group, size_t(press.tab));
        else if (press.part == Press::Close)
            shown->close();
    }

    return true;
}

void Tabs::PointerMoved() noexcept
{
    if (!s || !s->press.group || s->press.part != Press::TabPart || !s->press.event)
        return;

    const SkPoint d { cursor()->pos() - s->press.at };

    if (std::abs(d.x()) < DragOut && std::abs(d.y()) < DragOut)
        return;

    // Dragged out of the bar: its window leaves the group, under the pointer, still moving
    Group &g { *s->press.group };
    ToplevelRole *t { g.members[size_t(s->press.tab)].get() };
    const auto event { s->press.event };
    s->press = {};

    if (!t || !t->surface())
        return;

    ToplevelRole *shown { g.shownWindow() };
    const SkIRect place { shown ? WindowRect(*shown) : WindowRect(*t) };
    Leave(*t);

    const SkPoint p { cursor()->pos() };
    const Int32 w { place.width() };
    t->surface()->setPos(SkIPoint::Make(Int32(p.x()) - w / 2, Int32(p.y()) - 14));
    Repaint(*t);
    Raise(*t);
    StartMove(*t, *event);
}

void Tabs::Clear() noexcept
{
    s.reset();
}
