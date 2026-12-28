#include <Core/Snapping.h>
#include <Core/Crystals.h>
#include <Core/Log.h>
#include <Core/Tabs.h>
#include <Core/Tiling.h>
#include <Core/Workspaces.h>
#include <Roles/Surface.h>
#include <Roles/ToplevelRole.h>
#include <Seat/Output.h>
#include <Scene/Scene.h>
#include <Louvre/Louvre.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LToplevelMoveSession.h>
#include <Louvre/Roles/LToplevelResizeSession.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LSeat.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <CZ/Core/CZEventSource.h>
#include <CZ/Core/CZLinearAnimation.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/CZWeak.h>
#include <linux/input-event-codes.h>
#include <sys/inotify.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>

// Within this far of a corner, along an edge, means that quarter.
static constexpr Int32 CornerSize { 64 };

// The pointer this close to an edge touches it.
static constexpr Int32 EdgeSize { 2 };

// A snapped window is dragged away once the pointer moved this far.
static constexpr Int32 DragAway { 6 };

// Around and between snapped windows, with Margins on.
static constexpr Int32 MarginSize { 8 };

// The preview: the tiling prototype's blue, a lighter edge, fading in.
static constexpr SkColor PreviewColor { 0x592F7BFF };
static constexpr SkColor PreviewEdge { 0xE678AAFF };
static constexpr Int32 PreviewRadius { 10 };
static constexpr UInt32 FadeMs { 150 };

static void FadeStep(CZAnimation *fade) noexcept;

namespace
{
struct Settings
{
    bool edgeTiling { true }, menuBarFill { true }, altTiling { true }, margins { true }, tabs { false };
};

// Where a window was before it was snapped.
struct Saved
{
    SkISize size {};        // Its content (window geometry)
    LOutput *output { nullptr };
    bool left { false }, right { false }, top { false }, bottom { false }; // Its zone (none: the whole area)
    SkIPoint pos {};        // Where it was
    Int32 titlebar { 0 };   // The height its title bar added to that size
    bool wasZone[4] {};     // Filled from this zone (see Snapping::Fill()): it goes back to it

    bool shared { false };        // It filled the half until another window took one of its quarters
    bool sharedWhole { false };   // It filled the whole area until another window took a side

    bool whole() const noexcept { return !left && !right && !top && !bottom; }
};

// A desktop of an output, and where the lines between its snapped windows are (fractions of its area).
using Desk = std::pair<LOutput*, UInt32>;

struct Grid
{
    Float64 x { 0.5 }, y { 0.5 };
};

struct State
{
    Settings settings;
    std::shared_ptr<CZEventSource> watch;
    std::unordered_map<ToplevelRole*, Saved> snapped;

    std::map<Desk, Grid> grids; // Those not in the middle

    // A resize moving a line of the grid
    CZWeak<ToplevelRole> resizing;
    bool lineX { false }, lineY { false };

    bool room { false }; // A window may have left room for those that shared theirs (see Regain())

    // A move in progress
    CZWeak<ToplevelRole> moving;
    SkPoint moveStart {};
    SkIPoint movedFrom {};      // The window's position then (before it was snapped, if it was)
    bool restored { false };    // Dragged away: back to its size
    bool movedMaximized { false }; // It was maximized then
    LOutput *targetOutput { nullptr };
    SkIRect target {};          // Empty: none
    bool zone[4] {};            // The target's zone: left, right, top, bottom
    CZWeak<ToplevelRole> dropOn; // Onto this window's title bar: tabs (see Tabs)

    std::unique_ptr<AKRoundSolidColor> preview;
    CZLinearAnimation fade { FadeMs, FadeStep };
};
}

static std::unique_ptr<State> s;

static std::filesystem::path ConfigDir() noexcept
{
    if (const char *config { getenv("XDG_CONFIG_HOME") }; config && config[0] == '/')
        return std::filesystem::path(config) / "cz-crystals";

    const char *home { getenv("HOME") };
    return std::filesystem::path(home ? home : "/") / ".config" / "cz-crystals";
}

static std::string Trim(const std::string &text) noexcept
{
    const auto a { text.find_first_not_of(" \t\r") };

    if (a == std::string::npos)
        return {};

    return text.substr(a, text.find_last_not_of(" \t\r") - a + 1);
}

static Settings Load() noexcept
{
    Settings settings;
    std::ifstream file(ConfigDir() / "windows.conf");
    std::string line;

    while (std::getline(file, line))
    {
        line = Trim(line);

        if (line.empty() || line[0] == '#' || line[0] == '[')
            continue;

        const auto eq { line.find('=') };

        if (eq == std::string::npos)
            continue;

        const std::string key { Trim(line.substr(0, eq)) };
        const std::string value { Trim(line.substr(eq + 1)) };
        const bool on { value == "true" || value == "1" || value == "yes" };

        if (key == "EdgeTiling")       settings.edgeTiling = on;
        else if (key == "MenuBarFill") settings.menuBarFill = on;
        else if (key == "AltTiling")   settings.altTiling = on;
        else if (key == "Margins")     settings.margins = on;
        else if (key == "Tabs")        settings.tabs = on;
    }

    return settings;
}

/* --------------------------------- Preview --------------------------------- */

static void FadeStep(CZAnimation *fade) noexcept
{
    if (s && s->preview)
        s->preview->setOpacity(fade->value());
}

static void HidePreview() noexcept
{
    s->target = {};
    s->targetOutput = nullptr;
    s->dropOn.reset();
    s->fade.pause();

    if (s->preview)
    {
        s->preview->setVisible(false);
        s->preview->setParent(nullptr);
    }
}

static void ShowPreview(ToplevelRole &toplevel, LOutput *output, const SkIRect &rect) noexcept
{
    auto *out { static_cast<Output*>(output) };

    if (!out || !out->res || !toplevel.surface())
        return;

    const bool appearing { !s->preview || !s->preview->visible() };
    s->target = rect;
    s->targetOutput = output;

    if (!s->preview)
    {
        s->preview = std::make_unique<AKRoundSolidColor>(CZAdaptiveColor(PreviewColor), CZBorderRadius(PreviewRadius));
        s->preview->setStrokeColor(CZAdaptiveColor(PreviewEdge));
        s->preview->setStrokeWidth(1);
        s->preview->setPassive();
        s->preview->layout().setPositionType(YGPositionTypeAbsolute);
    }

    // Under the dragged window, above the others: next to it in its layer when it's there
    auto *surface { static_cast<Surface*>(toplevel.surface()) };
    AKContainer &layer { out->res->layers[Scene::Middle] };

    if (surface->workspaceClip.parent() == &layer)
    {
        if (s->preview->parent() != &layer)
            s->preview->setParent(&layer);

        s->preview->insertBefore(&surface->workspaceClip);
    }
    else if (s->preview->parent() != &out->res->layers[Scene::Overlay])
        s->preview->setParent(&out->res->layers[Scene::Overlay]);

    s->preview->layout().setPosition(YGEdgeLeft, rect.x() - output->pos().x());
    s->preview->layout().setPosition(YGEdgeTop, rect.y() - output->pos().y());
    s->preview->layout().setWidth(rect.width());
    s->preview->layout().setHeight(rect.height());
    s->preview->setVisible(true);

    if (appearing)
    {
        s->preview->setOpacity(0.f);
        s->fade.reset();
        s->fade.start();
    }
}

/* --------------------------------- Zones --------------------------------- */

static bool OutputAt(Int32 x, Int32 y) noexcept
{
    for (LOutput *o : compositor()->outputs())
        if (o->rect().contains(x, y))
            return true;

    return false;
}

static SkIRect Area(LOutput *output) noexcept
{
    return SkIRect::MakePtSize(output->pos() + output->availableGeometry().topLeft(), output->availableGeometry().size());
}

// Where the zones meet: the size of the left and top ones, and of what both sides share.
struct Cells
{
    Int32 margin, left, top, width, height;
};

static Cells CellsOf(LOutput *output, const Grid &grid) noexcept
{
    const Int32 m { s->settings.margins ? MarginSize : 0 };
    const SkIRect a { Area(output) };
    const Int32 w { std::max(2, a.width() - 3 * m) }, h { std::max(2, a.height() - 3 * m) };
    return { m, std::clamp(Int32(std::lround(w * grid.x)), 1, w - 1), std::clamp(Int32(std::lround(h * grid.y)), 1, h - 1), w, h };
}

// The zones of the available area (halves and quarters if the lines are in the middle), with the margins if on.
static SkIRect Part(LOutput *output, const Grid &grid, bool left, bool right, bool top, bool bottom) noexcept
{
    const Int32 m { s->settings.margins ? MarginSize : 0 };
    SkIRect a { Area(output) };
    a.inset(m, m);
    const Cells cells { CellsOf(output, grid) };
    Int32 x { a.x() }, y { a.y() }, width { a.width() }, height { a.height() };

    if (left)   width = cells.left;
    if (right)  { width = cells.width - cells.left; x = a.right() - width; }
    if (top)    height = cells.top;
    if (bottom) { height = cells.height - cells.top; y = a.bottom() - height; }

    return SkIRect::MakeXYWH(x, y, width, height);
}

static Grid GridOf(const Desk &desk) noexcept
{
    const auto it { s->grids.find(desk) };
    return it != s->grids.end() ? it->second : Grid {};
}

static bool OutputExists(const LOutput *output) noexcept
{
    const auto &outputs { compositor()->outputs() };
    return std::find(outputs.begin(), outputs.end(), output) != outputs.end();
}

static LOutput *OutputOf(const ToplevelRole &toplevel) noexcept;

// Snapped in the grid of that desktop (not filling it all).
static bool InGrid(const ToplevelRole &toplevel, const Saved &saved, const Desk &desk) noexcept
{
    return !saved.whole() && saved.output == desk.first && toplevel.desktopId == desk.second &&
           toplevel.surface() && OutputOf(toplevel) == desk.first;
}

// The grid a window dropped on that desktop finds: its lines in the middle again if no other one is seen at them.
static Grid GridFor(const ToplevelRole &toplevel, const Desk &desk) noexcept
{
    Grid grid;

    for (const auto &[other, saved] : s->snapped)
        if (other != &toplevel && !other->putAway() && InGrid(*other, saved, desk))
        {
            grid.x = GridOf(desk).x;

            if (saved.top || saved.bottom)
                grid.y = GridOf(desk).y;
        }

    return grid;
}

// Whether no other window of its desktop (even a minimized or maximized one, it comes back) has the other
// quarter of its half, or anything of the other half (@p half).
static bool RestFree(const ToplevelRole &toplevel, const Saved &own, bool half) noexcept
{
    for (const auto &[other, p] : s->snapped)
    {
        if (other == &toplevel || !other->surface() || p.output != own.output || other->desktopId != toplevel.desktopId || OutputOf(*other) != own.output)
            continue;

        const bool filled { p.whole() }; // Its zone is the one it goes back to
        const bool left { filled ? p.wasZone[0] : p.left }, right { filled ? p.wasZone[1] : p.right };
        const bool top { filled ? p.wasZone[2] : p.top }, bottom { filled ? p.wasZone[3] : p.bottom };

        if (half ? (own.left && right) || (own.right && left)
                 : ((own.left && left) || (own.right && right)) && ((own.top && bottom) || (own.bottom && top)))
            return false;
    }

    return true;
}

// Whether it's seen on that desktop, where it's snapped (or filling it).
static bool SeenIn(const ToplevelRole &toplevel, const Saved &saved, const Desk &desk) noexcept
{
    return saved.output == desk.first && toplevel.desktopId == desk.second && toplevel.surface() && toplevel.surface()->mapped() &&
           OutputOf(toplevel) == desk.first && !toplevel.putAway() && !toplevel.isMaximized() && !toplevel.isFullscreen() &&
           !toplevel.pendingConfiguration().windowState.has(CZWinMaximized | CZWinFullscreen);
}

// Whether it's seen in its zone of that desktop, at the left or right side.
static bool SeenAt(const ToplevelRole &toplevel, const Saved &saved, const Desk &desk, bool left) noexcept
{
    return !saved.whole() && saved.left == left && SeenIn(toplevel, saved, desk);
}

// Dropped on a half with a window in only one of its quarters: the other one.
static void FreeQuarter(const ToplevelRole &toplevel, const Desk &desk, bool (&zone)[4]) noexcept
{
    if (zone[2] || zone[3])
        return;

    bool top { false }, bottom { false };

    for (const auto &[other, saved] : s->snapped)
        if (other != &toplevel && SeenAt(*other, saved, desk, zone[0]))
        {
            // Covered by one filling the half: it goes over it, as if they weren't there
            if (!saved.top && !saved.bottom)
                return;

            top |= saved.top;
            bottom |= saved.bottom;
        }

    if (top != bottom)
    {
        zone[2] = bottom;
        zone[3] = top;
    }
}

// The desktop a window being moved would be dropped on. Only to snap it: it creates the output's workspaces.
static Desk DropDesk(LOutput *output) noexcept
{
    Workspaces *ws { Workspaces::Of(output) };
    return { output, ws ? ws->desktopId(ws->current()) : 0 };
}

static bool AltHeld() noexcept
{
    auto *kb { seat()->keyboard() };
    return kb && (kb->isKeyCodePressed(KEY_LEFTALT) || kb->isKeyCodePressed(KEY_RIGHTALT));
}

// Where the window would land, given where the pointer is.
static void FindTarget(ToplevelRole &toplevel) noexcept
{
    LOutput *output { cursor()->output() };

    // Fixed size ones can't fill a zone, nor take the size of a group's windows (as in Tiling)
    if (!output || toplevel.isMaximized() || toplevel.isFullscreen() || toplevel.fixedSize())
    {
        HidePreview();
        return;
    }

    const SkPoint pos { cursor()->pos() };
    const Int32 x { Int32(pos.x()) }, y { Int32(pos.y()) };
    const SkIRect full { output->rect() };
    const SkIRect area { Area(output) };

    // Only outer edges: past an edge shared with another output there's that output
    const bool atLeft { x <= full.left() + EdgeSize - 1 && !OutputAt(full.left() - 1, y) };
    const bool atRight { x >= full.right() - EdgeSize && !OutputAt(full.right(), y) };
    const bool atTop { (y < area.top() || y <= full.top() + EdgeSize - 1) && !OutputAt(x, full.top() - 1) };
    const bool nearTop { y < area.top() + CornerSize };
    const bool nearBottom { y >= area.bottom() - CornerSize };

    SkIRect rect {};

    ToplevelRole *dropOn { nullptr };

    bool zone[4] {};

    if (s->settings.edgeTiling && (atLeft || atRight))
    {
        zone[0] = atLeft; zone[1] = atRight; zone[2] = nearTop; zone[3] = nearBottom && !nearTop;
        const Desk desk { DropDesk(output) };
        FreeQuarter(toplevel, desk, zone);
        rect = Part(output, GridFor(toplevel, desk), zone[0], zone[1], zone[2], zone[3]);
    }
    else if (s->settings.menuBarFill && atTop)
        rect = Part(output, {}, false, false, false, false);
    else if ((dropOn = Tabs::DropTarget(toplevel, &rect)))
        ; // Onto another window's title bar: it's outlined
    else if (s->settings.altTiling && AltHeld() && full.contains(x, y))
    {
        zone[0] = x < area.x() + area.width() / 2;
        zone[1] = !zone[0];
        const Desk desk { DropDesk(output) };
        FreeQuarter(toplevel, desk, zone);
        rect = Part(output, GridFor(toplevel, desk), zone[0], zone[1], zone[2], zone[3]);
    }

    if (rect.isEmpty())
    {
        HidePreview();
        return;
    }

    if (rect != s->target || output != s->targetOutput || !s->preview || !s->preview->visible())
        ShowPreview(toplevel, output, rect);

    s->dropOn.reset(dropOn);
    std::copy(std::begin(zone), std::end(zone), std::begin(s->zone));
}

/* --------------------------------- Moves --------------------------------- */

// A snapped window dragged away: back to its size, under the pointer at the same spot of its title bar.
static void Restore(ToplevelRole &toplevel, LToplevelMoveSession &session) noexcept
{
    s->restored = true;
    const auto it { s->snapped.find(&toplevel) };

    if (it == s->snapped.end() || !toplevel.surface())
        return;

    const SkISize was { it->second.size };
    const bool keepSize { s->movedMaximized || it->second.whole() };
    const SkIPoint from { it->second.pos };
    Tabs::StayHere(toplevel);
    s->snapped.erase(it);

    // Maximized or filling the area: it's moved at the size it has, like macOS
    if (keepSize)
        return;

    s->movedFrom = from;

    const SkPoint pointer { cursor()->pos() };
    const SkIPoint pos { toplevel.surface()->pos() };
    const Int32 width { std::max(1, toplevel.windowGeometry().width()) };
    const Float32 at { std::clamp((pointer.x() - pos.x()) / Float32(width), 0.f, 1.f) };
    const SkIPoint to { Int32(std::lround(pointer.x() - at * was.width())), pos.y() };

    // The move goes on from the new place
    const auto event { session.triggeringEvent().copy() };
    const LMargins constraints { session.constraints() };
    session.stop();
    toplevel.surface()->setPos(to);
    toplevel.configureSize(was.width(), was.height());
    session.start(*event, SkIPoint(Int32(pointer.x()), Int32(pointer.y())));
    session.setConstraints(constraints);
}

// In its place: the zone's part of the area, less the bar of its group if it has one.
// @p wait: a group goes there once it has the size (see Tabs::PlaceWhenReady()).
static void PlaceSnapped(ToplevelRole &toplevel, LOutput *output, const SkIRect &rect, bool wait = false) noexcept
{
    SkIRect place { rect };
    toplevel.forgetPlaces();

    if (Tabs::Grouped(toplevel))
    {
        const Int32 space { Tabs::BarSpace(rect, output) };
        place = SkIRect::MakeLTRB(rect.left(), rect.top() + space, rect.right(), rect.bottom());

        if (wait)
        {
            Tabs::PlaceWhenReady(toplevel, place, space);
            return;
        }

        // On its way there already
        if (Tabs::NextPlace(toplevel) == place)
            return;

        Tabs::StayHere(toplevel);
        Tabs::SetBarSpace(toplevel, space);
    }

    // The surface position is the top-left of the whole window, title bar included (see ToplevelRole)
    toplevel.surface()->setPos(place.topLeft());
    toplevel.configureSize(place.width(), std::max(1, place.height() - toplevel.pendingTitlebarHeight()));
}

// To its zone from where it is, once it has the size for it.
static void GoToZone(ToplevelRole &toplevel, const Saved &saved) noexcept
{
    const SkIRect rect { Part(saved.output, GridOf({ saved.output, toplevel.desktopId }), saved.left, saved.right, saved.top, saved.bottom) };

    if (Tabs::Grouped(toplevel))
        PlaceSnapped(toplevel, saved.output, rect, !toplevel.putAway());
    else
        toplevel.placeWithSize(rect.topLeft(), SkISize::Make(rect.width(), std::max(1, rect.height() - toplevel.pendingTitlebarHeight())));
}

// @p toplevel was dropped on that zone: the one filling the whole area (the one seen, if there are
// several) takes the other half, and those filling only that half the other quarter.
static void ShareRoom(const ToplevelRole &toplevel, const Desk &desk, const bool (&zone)[4]) noexcept
{
    ToplevelRole *filling { nullptr };

    for (LSurface *surface : compositor()->surfaces())
        if (auto *other { static_cast<ToplevelRole*>(surface->toplevel()) }; other && other != &toplevel && !Tiling::Tiled(*other))
            if (const auto it { s->snapped.find(other) }; it != s->snapped.end() && it->second.whole() && SeenIn(*other, it->second, desk))
                filling = other; // From the bottom up

    if (filling)
    {
        Saved &saved { s->snapped[filling] };
        saved.left = zone[1];
        saved.right = zone[0];
        saved.sharedWhole = true;
        GoToZone(*filling, saved);
    }

    if (!zone[2] && !zone[3])
        return;

    for (auto &[other, saved] : s->snapped)
    {
        if (other == &toplevel || saved.top || saved.bottom || !SeenAt(*other, saved, desk, zone[0]))
            continue;

        saved.top = zone[3];
        saved.bottom = zone[2];
        saved.shared = true;
        GoToZone(*other, saved);
    }
}

// Whether what it shared is free again: then its zone is that one.
static bool RegainZone(const ToplevelRole &toplevel, Saved &saved) noexcept
{
    bool regained { false };

    if (saved.shared && (saved.top || saved.bottom) && RestFree(toplevel, saved, false))
    {
        saved.top = saved.bottom = saved.shared = false;
        regained = true;
    }

    if (saved.sharedWhole && !saved.whole() && !saved.top && !saved.bottom && RestFree(toplevel, saved, true))
    {
        saved.left = saved.right = saved.sharedWhole = false;
        regained = true;
    }

    return regained;
}

// Those that shared their half, or the whole area, get it back once nobody is in the rest. Not in the middle of a
// move or resize: once it ends.
static void Regain() noexcept
{
    if (!s || !s->room || s->moving.get() || s->resizing.get())
        return;

    for (auto *session : seat()->toplevelResizeSessions())
        if (session->isActive())
            return;

    s->room = false;

    for (auto &[toplevel, saved] : s->snapped)
    {
        // Maximized or fullscreen: when it comes back (see RoomLeft())
        if (!OutputExists(saved.output) || !InGrid(*toplevel, saved, { saved.output, toplevel->desktopId }) ||
            toplevel->isMaximized() || toplevel->isFullscreen() ||
            toplevel->pendingConfiguration().windowState.has(CZWinMaximized | CZWinFullscreen))
            continue;

        if (RegainZone(*toplevel, saved))
            GoToZone(*toplevel, saved);
    }
}

void Snapping::RoomLeft() noexcept
{
    if (!s || s->room || s->snapped.empty())
        return;

    s->room = true;
    CZTimer::OneShot(0, [](CZTimer *) { Regain(); });
}

SkIRect Snapping::Cell(const ToplevelRole &toplevel) noexcept
{
    if (!s || !toplevel.surface())
        return {};

    const auto it { s->snapped.find(const_cast<ToplevelRole*>(&toplevel)) };

    if (it == s->snapped.end() || !OutputExists(it->second.output) || OutputOf(toplevel) != it->second.output)
        return {};

    const Saved &p { it->second };
    return Part(p.output, GridOf({ p.output, toplevel.desktopId }), p.left, p.right, p.top, p.bottom);
}

// The settings changed (e.g. the margins): the snapped windows take their place again.
static void PlaceAll() noexcept
{
    const auto &outputs { compositor()->outputs() };

    for (auto &[toplevel, saved] : s->snapped)
        if (toplevel->surface() && toplevel != s->moving.get() && !toplevel->isMaximized() && !toplevel->isFullscreen() &&
            std::find(outputs.begin(), outputs.end(), saved.output) != outputs.end())
            PlaceSnapped(*toplevel, saved.output, Part(saved.output, GridOf({ saved.output, toplevel->desktopId }), saved.left, saved.right, saved.top, saved.bottom));
}

/* --------------------------------- Resizing --------------------------------- */

// Whether the edges being dragged are on lines of the grid: then it moves them.
static bool ResizeBegins(ToplevelRole &toplevel, const Saved &saved) noexcept
{
    const CZBitset<CZEdge> edges { toplevel.resizeEdges };
    s->lineX = (saved.left && edges.has(CZEdgeRight)) || (saved.right && edges.has(CZEdgeLeft));
    s->lineY = (saved.top && edges.has(CZEdgeBottom)) || (saved.bottom && edges.has(CZEdgeTop));

    if ((!s->lineX && !s->lineY) || Tiling::Tiled(toplevel) || !OutputExists(saved.output) ||
        !InGrid(toplevel, saved, { saved.output, toplevel.desktopId }))
        return false;

    toplevel.forgetPlaces();
    s->resizing = &toplevel;
    return true;
}

// Every window of the grid where its lines are now. @p ended: also those that already have their size are
// told it again, the parked tabs follow then (see Tabs).
static void PlaceGrid(const Desk &desk, bool ended) noexcept
{
    const Grid grid { GridOf(desk) };

    for (auto &[toplevel, saved] : s->snapped)
    {
        if (!InGrid(*toplevel, saved, desk) || toplevel == s->moving.get() || toplevel->isMaximized() || toplevel->isFullscreen() ||
            toplevel->pendingConfiguration().windowState.has(CZWinMaximized | CZWinFullscreen))
            continue;

        SkIRect place { Part(desk.first, grid, saved.left, saved.right, saved.top, saved.bottom) };

        if (Tabs::Grouped(*toplevel))
        {
            place.fTop += Tabs::BarSpace(place, desk.first);
            Tabs::StayHere(*toplevel);
        }

        const SkISize size { place.width(), std::max(1, place.height() - toplevel->pendingTitlebarHeight()) };

        // The one being resized: its session places it (the edges not dragged stay)
        if (toplevel == s->resizing.get())
            toplevel->configureSize(size);
        else
            toplevel->placeWithSize(place.topLeft(), size, ended);
    }
}

// The pointer moved: the lines go where the window being resized would end, no one below its least.
static void ResizeMoved(ToplevelRole &toplevel) noexcept
{
    const auto own { s->snapped.find(&toplevel) };

    if (own == s->snapped.end() || !OutputExists(own->second.output))
        return;

    const Saved &saved { own->second };
    const Desk desk { saved.output, toplevel.desktopId };
    Grid grid { GridOf(desk) };
    const Cells cells { CellsOf(desk.first, grid) };

    // With the bar of a group above it
    const auto barOf = [&](ToplevelRole &t, const Saved &p) {
        return Tabs::Grouped(t) ? Tabs::BarSpace(Part(desk.first, grid, p.left, p.right, p.top, p.bottom), desk.first) : 0;
    };

    // The least at each side of the lines
    Int32 left { 1 }, right { 1 }, top { 1 }, bottom { 1 };

    for (auto &[other, p] : s->snapped)
    {
        if (!InGrid(*other, p, desk) || other->putAway())
            continue;

        const SkISize least { other->leastSize() };
        const Int32 height { least.height() + barOf(*other, p) };

        if (p.left)   left = std::max(left, least.width());
        if (p.right)  right = std::max(right, least.width());
        if (p.top)    top = std::max(top, height);
        if (p.bottom) bottom = std::max(bottom, height);
    }

    // What its session asks for, from the pointer. If both sides don't fit, the line stays
    const SkISize wanted { toplevel.pendingConfiguration().size };

    if (s->lineX && left + right <= cells.width)
        grid.x = Float64(std::clamp(saved.left ? wanted.width() : cells.width - wanted.width(), left, cells.width - right)) / cells.width;

    if (s->lineY && top + bottom <= cells.height)
    {
        const Int32 height { wanted.height() + toplevel.pendingTitlebarHeight() + barOf(toplevel, saved) };
        grid.y = Float64(std::clamp(saved.top ? height : cells.height - height, top, cells.height - bottom)) / cells.height;
    }

    s->grids[desk] = grid;
    PlaceGrid(desk, false);
}

static void ResizeEnded(ToplevelRole &toplevel) noexcept
{
    s->resizing.reset();
    const auto it { s->snapped.find(&toplevel) };

    if (it != s->snapped.end() && OutputExists(it->second.output))
        PlaceGrid({ it->second.output, toplevel.desktopId }, true);
}

bool Snapping::Resizing(ToplevelRole &toplevel) noexcept
{
    return s && s->resizing.get() && s->snapped.count(&toplevel);
}

static void MoveEnded(ToplevelRole &toplevel) noexcept
{
    const SkIRect rect { s->target };
    const bool zone[4] { s->zone[0], s->zone[1], s->zone[2], s->zone[3] };
    LOutput *output { s->targetOutput };
    ToplevelRole *dropOn { s->dropOn.get() };
    HidePreview();
    s->moving.reset();

    if (dropOn)
    {
        s->snapped.erase(&toplevel);
        Tabs::Join(toplevel, *dropOn);
        return;
    }

    // A group moved freely (not just clicked where it's snapped): its bar right above its window
    if (rect.isEmpty() && Tabs::Grouped(toplevel) && !s->snapped.count(&toplevel))
    {
        Tabs::StayHere(toplevel);
        Tabs::SetBarSpace(toplevel, Tabs::BarHeight());
    }

    if (rect.isEmpty() || !toplevel.surface() || toplevel.isMaximized() || toplevel.isFullscreen())
        return;

    // The size it had before, kept when it goes from one zone to another
    if (!s->snapped.count(&toplevel))
    {
        s->snapped[&toplevel].size = SkISize::Make(toplevel.windowGeometry().width(), toplevel.windowGeometry().height());
        s->snapped[&toplevel].pos = s->movedFrom;
        s->snapped[&toplevel].titlebar = toplevel.pendingTitlebarHeight();
    }

    Saved &saved { s->snapped[&toplevel] };
    std::fill(std::begin(saved.wasZone), std::end(saved.wasZone), false);
    saved.shared = saved.sharedWhole = false;
    saved.output = output;

    // Alone in the grid: its lines are in the middle again
    if (rect != Part(output, {}, false, false, false, false))
    {
        const Desk desk { DropDesk(output) };
        s->grids[desk] = GridFor(toplevel, desk);
        ShareRoom(toplevel, desk, zone);
    }

    saved.left = zone[0]; saved.right = zone[1]; saved.top = zone[2]; saved.bottom = zone[3];
    PlaceSnapped(toplevel, output, rect, true);
}

/* --------------------------------- Filled groups --------------------------------- */

// The saved place of the shown window of the group of @p toplevel, if the group fills the area.
static Saved *FilledPlace(ToplevelRole &toplevel) noexcept
{
    if (!s || s->snapped.empty() || !Tabs::Grouped(toplevel))
        return nullptr;

    const auto it { s->snapped.find(Tabs::Members(toplevel).back()) };
    return it != s->snapped.end() && it->second.whole() ? &it->second : nullptr;
}

// The output most of the window is on.
static LOutput *OutputOf(const ToplevelRole &toplevel) noexcept
{
    const SkIRect rect { SkIRect::MakePtSize(toplevel.surface()->pos(), toplevel.windowGeometry().size()) };
    LOutput *output { nullptr };
    Int64 best { 0 };

    for (LOutput *o : compositor()->outputs())
        if (SkIRect part; part.intersect(o->rect(), rect) && Int64(part.width()) * part.height() > best)
        {
            best = Int64(part.width()) * part.height();
            output = o;
        }

    return output ? output : cursor()->output();
}

bool Snapping::Filled(ToplevelRole &toplevel) noexcept
{
    return FilledPlace(toplevel) != nullptr;
}

SkIRect Snapping::FilledFrom(ToplevelRole &toplevel) noexcept
{
    const Saved *saved { FilledPlace(toplevel) };
    return saved ? SkIRect::MakePtSize(saved->pos, saved->size) : SkIRect {};
}

void Snapping::Fill(ToplevelRole &toplevel, const SkIRect *back) noexcept
{
    ToplevelRole &shown { *Tabs::Members(toplevel).back() };

    if (!s || !shown.surface() || !Tabs::Grouped(shown))
        return;

    LOutput *output { OutputOf(shown) };

    if (!output)
        return;

    shown.moveSession().stop();
    shown.resizeSession().stop();

    const auto [it, fresh] { s->snapped.try_emplace(&shown) };
    Saved &saved { it->second };

    if (fresh || back)
    {
        // Where it is, or was about to be
        const SkIRect next { Tabs::NextPlace(shown) };
        saved.titlebar = shown.pendingTitlebarHeight();
        saved.pos = back ? back->topLeft() : next.isEmpty() ? shown.surface()->pos() : next.topLeft();
        saved.size = back ? back->size() : next.isEmpty() ? shown.windowGeometry().size()
                                                          : SkISize::Make(next.width(), std::max(1, next.height() - saved.titlebar));
    }
    else if (!saved.whole())
    {
        // From half or a quarter of the screen: back to it
        const bool zone[4] { saved.left, saved.right, saved.top, saved.bottom };
        std::copy(std::begin(zone), std::end(zone), std::begin(saved.wasZone));
    }

    saved.left = saved.right = saved.top = saved.bottom = false;
    saved.output = output;
    PlaceSnapped(shown, output, Part(output, {}, false, false, false, false), !back); // Joining it: with the new tab, now
}

void Snapping::Unfill(ToplevelRole &toplevel) noexcept
{
    Saved *saved { FilledPlace(toplevel) };
    ToplevelRole &shown { *Tabs::Members(toplevel).back() };

    if (!saved || !shown.surface())
        return;

    LOutput *output { OutputOf(shown) };

    if (!output)
        return;

    shown.moveSession().stop();
    shown.resizeSession().stop();

    const auto hasZone = [](const Saved &p) { return std::any_of(std::begin(p.wasZone), std::end(p.wasZone), [](bool z) { return z; }); };

    // It shared the area with a window that left meanwhile: back where it was before all that
    if (hasZone(*saved) && saved->sharedWhole)
    {
        Saved was { *saved };
        was.left = was.wasZone[0]; was.right = was.wasZone[1]; was.top = was.wasZone[2]; was.bottom = was.wasZone[3];

        if (RegainZone(shown, was) && was.whole())
        {
            std::fill(std::begin(saved->wasZone), std::end(saved->wasZone), false);
            saved->shared = saved->sharedWhole = false;
        }
    }

    if (hasZone(*saved))
    {
        saved->left = saved->wasZone[0]; saved->right = saved->wasZone[1]; saved->top = saved->wasZone[2]; saved->bottom = saved->wasZone[3];
        std::fill(std::begin(saved->wasZone), std::end(saved->wasZone), false);
        saved->output = output;

        RegainZone(shown, *saved); // Whoever was in the other quarter left meanwhile
        PlaceSnapped(shown, output, Part(output, GridOf({ output, shown.desktopId }), saved->left, saved->right, saved->top, saved->bottom), true);
        return;
    }

    // Back in its tile
    if (Tiling::Tiled(shown))
    {
        s->snapped.erase(&shown);
        Tabs::StayHere(shown);
        Tabs::SetBarSpace(shown, Tabs::BarHeight());
        Tiling::LayoutAll();
        return;
    }

    // Inside the area, its bar and title bar too
    const SkIRect avail { shown.placeArea(output) };
    const Int32 titlebar { shown.pendingTitlebarHeight() };
    SkIPoint pos { saved->pos };
    SkISize size { saved->size };
    s->snapped.erase(&shown);

    if (size.isEmpty())
        size = SkISize::Make(avail.width() * 2 / 3, avail.height() * 2 / 3);

    size = SkISize::Make(std::min(size.width(), avail.width()), std::max(1, std::min(size.height(), avail.height() - titlebar)));

    // On another output: centered
    if (!SkIRect::Intersects(SkIRect::MakePtSize(pos, size), avail))
        pos = SkIPoint::Make(avail.x() + (avail.width() - size.width()) / 2, avail.y() + (avail.height() - size.height() - titlebar) / 2);

    pos.fX = std::clamp(pos.x(), avail.x(), std::max(avail.x(), avail.right() - size.width()));
    pos.fY = std::clamp(pos.y(), avail.y(), std::max(avail.y(), avail.bottom() - size.height() - titlebar));
    Tabs::PlaceWhenReady(shown, SkIRect::MakeXYWH(pos.x(), pos.y(), size.width(), size.height() + titlebar), Tabs::BarHeight());
}

bool Snapping::KeepFilled(ToplevelRole &toplevel, LOutput *output) noexcept
{
    Saved *saved { FilledPlace(toplevel) };

    if (!saved || !output || !toplevel.surface() || Tabs::Shown(toplevel) != &toplevel)
        return false;

    saved->output = output;
    PlaceSnapped(toplevel, output, Part(output, {}, false, false, false, false));
    return true;
}

void Snapping::TakesPlace(ToplevelRole &was, ToplevelRole &now, bool both) noexcept
{
    if (!s || &was == &now)
        return;

    s->snapped.erase(&now);
    const auto it { s->snapped.find(&was) };

    if (it == s->snapped.end())
        return;

    // The same whole size, title bar included (@p was may be gone, its own is unknown by then)
    Saved saved { it->second };
    saved.size.fHeight = std::max(1, saved.size.height() + saved.titlebar - now.pendingTitlebarHeight());
    saved.titlebar = now.pendingTitlebarHeight();

    if (!both)
        s->snapped.erase(it);

    s->snapped[&now] = saved;
}

void Snapping::PointerMoved() noexcept
{
    if (!s)
        return;

    // Resized by hand: with the others of its grid, or no longer snapped
    if (!s->resizing.get())
        for (auto *session : seat()->toplevelResizeSessions())
            if (auto *toplevel { static_cast<ToplevelRole*>(session->toplevel()) }; session->isActive())
                if (const auto it { s->snapped.find(toplevel) }; it != s->snapped.end() && !ResizeBegins(*toplevel, it->second))
                {
                    s->snapped.erase(it);
                    RoomLeft();
                }

    if (ToplevelRole *resizing { s->resizing.get() })
    {
        // Ended, maybe without a release seen here
        if (resizing->resizeSession().isActive())
            ResizeMoved(*resizing);
        else
            ResizeEnded(*resizing);
    }

    // A filled group tiled automatically is dragged: back to its tile, or where it's dropped
    for (auto *session : seat()->toplevelMoveSessions())
        if (auto *toplevel { static_cast<ToplevelRole*>(session->toplevel()) }; session->isActive() && s->snapped.count(toplevel) && Tiling::Tiled(*toplevel))
            s->snapped.erase(toplevel);

    // A move began (not of a window tiled automatically)
    if (!s->moving.get())
        for (auto *session : seat()->toplevelMoveSessions())
            if (auto *toplevel { static_cast<ToplevelRole*>(session->toplevel()) }; session->isActive() && !Tiling::Tiled(*toplevel))
            {
                s->moving = toplevel;
                toplevel->forgetPlaces();
                s->movedMaximized = toplevel->isMaximized(); // Its drag takes the state away
                s->moveStart = cursor()->pos();
                s->movedFrom = toplevel->surface() ? toplevel->surface()->pos() : SkIPoint {};
                s->restored = false;
            }

    ToplevelRole *toplevel { s->moving.get() };

    if (!toplevel)
        return;

    // Ended without a release seen here (e.g. the window was minimized)
    if (!toplevel->moveSession().isActive())
    {
        s->moving.reset();
        HidePreview();
        s->room = false;
        RoomLeft();
        return;
    }

    if (!s->restored && s->snapped.count(toplevel))
    {
        const SkPoint d { cursor()->pos() - s->moveStart };

        if (std::abs(d.x()) >= DragAway || std::abs(d.y()) >= DragAway)
            Restore(*toplevel, toplevel->moveSession());
    }

    FindTarget(*toplevel);
}

void Snapping::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    if (!s || e.pressed || e.button != BTN_LEFT || (!s->moving.get() && !s->resizing.get() && !s->room))
        return;

    // Once the release was handled: the session is stopped by then
    CZTimer::OneShot(0, [](CZTimer *) {
        if (!s)
            return;

        if (ToplevelRole *moving { s->moving.get() }; moving && !moving->moveSession().isActive())
        {
            MoveEnded(*moving);
            s->room = true;
        }

        if (ToplevelRole *resizing { s->resizing.get() }; resizing && !resizing->resizeSession().isActive())
            ResizeEnded(*resizing);

        Regain();
    });
}

void Snapping::Removed(ToplevelRole &toplevel) noexcept
{
    if (!s)
        return;

    const bool snapped { s->snapped.erase(&toplevel) > 0 };

    if (s->moving.get() == &toplevel)
    {
        s->moving.reset();
        HidePreview();
        s->room = false;
        RoomLeft();
    }
    else if (snapped)
        RoomLeft();
}

bool Snapping::TabsEnabled() noexcept
{
    return s && s->settings.tabs;
}

/* --------------------------------- Settings --------------------------------- */

void Snapping::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = Load();

    // Changes: the file may be renamed into place, watch the directory
    const auto dir { ConfigDir() };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const int fd { inotify_init1(IN_NONBLOCK | IN_CLOEXEC) };

    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0)
    {
        if (fd >= 0)
            close(fd);

        Log(CZWarning, CZLN, "Can't watch {}: window settings apply on restart only", dir.string());
        return;
    }

    s->watch = CZEventSource::Make(fd, EPOLLIN, CZOwn::Own, [](int fd, UInt32, CZEventSource *) {
        alignas(inotify_event) char buf[4096];
        ssize_t n;
        bool changed { false };

        while ((n = read(fd, buf, sizeof(buf))) > 0)
            for (char *p = buf; p < buf + n;)
            {
                auto *ev { reinterpret_cast<inotify_event*>(p) };

                if (ev->len > 0 && std::string(ev->name) == "windows.conf")
                    changed = true;

                p += sizeof(inotify_event) + ev->len;
            }

        if (changed && s)
        {
            s->settings = Load();
            Tabs::SettingsChanged(); // Off: the groups come apart
            PlaceAll();              // E.g. the margins
        }
    });
}

void Snapping::Clear() noexcept
{
    s.reset();
}
