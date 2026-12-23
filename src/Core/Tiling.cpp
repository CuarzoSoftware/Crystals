#include <Core/Tiling.h>
#include <Core/Crystals.h>
#include <Core/Log.h>
#include <Core/Workspaces.h>
#include <Roles/ToplevelRole.h>
#include <Seat/Output.h>
#include <Scene/Scene.h>
#include <Louvre/Louvre.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LSeat.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <CZ/Core/CZEventSource.h>
#include <CZ/Core/CZTimer.h>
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
#include <vector>

// The outer quarter of a tile means "on this side of it".
static constexpr Float32 Edge { 0.25f };

// The least a tile keeps when its neighbour is resized.
static constexpr Float64 MinShare { 0.1 };

// A second layout, for clients that answer the first one late.
static constexpr UInt32 SettleMs { 120 };

// Where a dragged window would land.
static constexpr SkColor PreviewColor { 0x592F7BFF };
static constexpr Int32 PreviewRadius { 10 };

namespace
{
enum class Side { Left, Right, Top, Bottom, Center };

struct Rule
{
    std::string appId, title;
};

struct Settings
{
    bool enabled { false };
    Int32 gap { 2 };
    bool gapHiddenOnSingle { true };
    std::vector<Rule> rules;
};

// A leaf holds a window, an inner node splits its room between its kids.
struct Node
{
    Node *parent { nullptr };
    SkIRect rect {};
    CZWeak<ToplevelRole> window;                // Leaves
    bool horizontal { true };                   // Inner nodes: side by side, else one above the other
    std::vector<std::unique_ptr<Node>> kids;
    std::vector<Float64> shares;
    bool leaf() const noexcept { return kids.empty(); }
};

// A desktop of an output.
using Key = std::pair<LOutput*, UInt32>;

struct State
{
    Settings settings;
    std::map<Key, std::unique_ptr<Node>> roots;
    std::unordered_map<ToplevelRole*, Node*> where;
    std::map<Key, CZWeak<ToplevelRole>> last;   // The window active last on each desktop
    std::shared_ptr<CZEventSource> watch;
    CZTimer settle;

    // A drag or resize in progress
    CZWeak<ToplevelRole> moving, resizing;
    std::unique_ptr<AKRoundSolidColor> preview;
    Node *dropNode { nullptr };
    Side dropSide { Side::Center };
    Key dropKey { nullptr, 0 };
    bool dropEmpty { false };                   // Onto a desktop without tiles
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
    Settings st;
    std::ifstream file { ConfigDir() / "tiling.conf" };
    std::string line;

    while (std::getline(file, line))
    {
        line = Trim(line);
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        const std::string key { Trim(line.substr(0, eq)) };
        const std::string value { Trim(line.substr(eq + 1)) };

        if (key == "Enabled")
            st.enabled = value == "true" || value == "1";
        else if (key == "Gap")
            st.gap = std::clamp(std::atoi(value.c_str()), 0, 64);
        else if (key == "GapHiddenOnSingle")
            st.gapHiddenOnSingle = value == "true" || value == "1";
        else if (key == "Float")
        {
            const auto bar { value.find('|') };
            Rule rule { Trim(value.substr(0, bar)), bar == std::string::npos ? std::string() : Trim(value.substr(bar + 1)) };

            if (!rule.appId.empty() || !rule.title.empty())
                st.rules.emplace_back(std::move(rule));
        }
    }

    return st;
}

static bool FloatedByRule(const ToplevelRole &toplevel) noexcept
{
    const std::string &appId { toplevel.appId() };
    const std::string &title { toplevel.title() };

    for (const Rule &rule : s->settings.rules)
    {
        if (!rule.appId.empty() && appId.find(rule.appId) == std::string::npos)
            continue;

        if (rule.title.empty())
        {
            if (!rule.appId.empty())
                return true;

            continue;
        }

        size_t at { 0 };

        while (at <= rule.title.size())
        {
            const auto comma { rule.title.find(',', at) };
            const std::string part { Trim(rule.title.substr(at, comma == std::string::npos ? std::string::npos : comma - at)) };

            if (!part.empty())
            {
                if (part[0] == '!' ? title.find(part.substr(1)) == std::string::npos : title.find(part) != std::string::npos)
                    return true;
            }

            if (comma == std::string::npos)
                break;

            at = comma + 1;
        }
    }

    return false;
}

static bool Tileable(ToplevelRole &toplevel) noexcept
{
    LSurface *surface { toplevel.surface() };

    if (!surface || !surface->mapped() || surface->parent() || toplevel.isMinimized() || toplevel.desktopId == 0)
        return false;

    // Fixed size ones (e.g. dialogs of their own) can't fill a tile
    const SkISize min { toplevel.minSize() }, max { toplevel.maxSize() };

    if ((max.width() != 0 && max.width() == min.width()) || (max.height() != 0 && max.height() == min.height()))
        return false;

    return !FloatedByRule(toplevel);
}

static LOutput *OutputOf(ToplevelRole &toplevel) noexcept
{
    if (Workspaces *ws { Workspaces::Find(toplevel.surface()) })
        return &ws->output();

    return cursor()->output();
}

static Key KeyOf(ToplevelRole &toplevel) noexcept
{
    return { OutputOf(toplevel), toplevel.desktopId };
}

static Node *RootOf(Node *node) noexcept
{
    while (node->parent)
        node = node->parent;

    return node;
}

static bool KeyOfNode(Node *node, Key &key) noexcept
{
    node = RootOf(node);

    for (const auto &[k, root] : s->roots)
    {
        if (root.get() == node)
        {
            key = k;
            return true;
        }
    }

    return false;
}

static void Leaves(Node *node, std::vector<Node*> &out) noexcept
{
    if (!node)
        return;

    if (node->leaf())
        out.push_back(node);
    else
        for (auto &kid : node->kids)
            Leaves(kid.get(), out);
}

static size_t IndexIn(Node *parent, Node *kid) noexcept
{
    for (size_t i = 0; i < parent->kids.size(); i++)
        if (parent->kids[i].get() == kid)
            return i;

    return 0;
}

/* --------------------------------- Placing --------------------------------- */

// Where a window goes in its tile: the tile minus half the gap on each side.
static SkIRect Inner(const SkIRect &rect, Int32 gap) noexcept
{
    const Int32 half { gap / 2 };
    return SkIRect::MakeXYWH(rect.x() + half, rect.y() + half, std::max(1, rect.width() - gap), std::max(1, rect.height() - gap));
}

static Int32 GapOf(Node *root) noexcept
{
    return root->leaf() && s->settings.gapHiddenOnSingle ? 0 : s->settings.gap;
}

static void Place(Node *node, const SkIRect &rect, Int32 gap) noexcept
{
    node->rect = rect;

    if (!node->leaf())
    {
        const Int32 total { node->horizontal ? rect.width() : rect.height() };
        Int32 at { node->horizontal ? rect.x() : rect.y() };

        for (size_t i = 0; i < node->kids.size(); i++)
        {
            const bool last { i == node->kids.size() - 1 };
            const Int32 size { last ? (node->horizontal ? rect.right() : rect.bottom()) - at : Int32(std::lround(total * node->shares[i])) };
            Place(node->kids[i].get(), node->horizontal ? SkIRect::MakeXYWH(at, rect.y(), size, rect.height())
                                                        : SkIRect::MakeXYWH(rect.x(), at, rect.width(), size), gap);
            at += size;
        }

        return;
    }

    ToplevelRole *toplevel { node->window.get() };

    // Left alone while maximized or fullscreen, or while the user holds it
    if (!toplevel || !toplevel->surface() || toplevel == s->moving.get() ||
        toplevel->pendingConfiguration().windowState.has(CZWinMaximized | CZWinFullscreen) ||
        toplevel->isMaximized() || toplevel->isFullscreen())
        return;

    // The surface position is the top-left of the whole window, title bar included (see ToplevelRole)
    const SkIRect inner { Inner(rect, gap) };
    toplevel->surface()->setPos(inner.topLeft());
    toplevel->configureSize(inner.width(), std::max(1, inner.height() - toplevel->pendingTitlebarHeight()));
}

static void Layout(const Key &key, bool again = true) noexcept
{
    const auto it { s->roots.find(key) };

    if (it == s->roots.end() || !key.first)
        return;

    // Gone (its windows are tiled again elsewhere, see OutputsChanged())
    const auto &outputs { compositor()->outputs() };

    if (std::find(outputs.begin(), outputs.end(), key.first) == outputs.end())
        return;

    LOutput *output { key.first };
    const SkIRect area { SkIRect::MakePtSize(output->pos() + output->availableGeometry().topLeft(), output->availableGeometry().size()) };

    if (area.isEmpty())
        return;

    Place(it->second.get(), area, GapOf(it->second.get()));

    if (again)
        s->settle.start(SettleMs);
}

void Tiling::LayoutAll() noexcept
{
    if (!s || !s->settings.enabled)
        return;

    for (const auto &[key, root] : s->roots)
        Layout(key);
}

/* --------------------------------- The tree --------------------------------- */

// Puts a window on a side of a leaf.
static void Insert(ToplevelRole &toplevel, Node *target, Side side, const Key &key) noexcept
{
    auto leaf { std::make_unique<Node>() };
    leaf->window = &toplevel;
    s->where[&toplevel] = leaf.get();

    const bool horizontal { side == Side::Left || side == Side::Right };
    const bool first { side == Side::Left || side == Side::Top };
    Node *parent { target->parent };

    // One more kid of the same row or column: it shares the target's room
    if (parent && parent->horizontal == horizontal)
    {
        const size_t at { IndexIn(parent, target) };
        const Float64 half { parent->shares[at] / 2 };
        parent->shares[at] = half;
        leaf->parent = parent;
        parent->kids.insert(parent->kids.begin() + (first ? at : at + 1), std::move(leaf));
        parent->shares.insert(parent->shares.begin() + (first ? at : at + 1), half);
        return;
    }

    // A new row or column takes the target's place
    auto split { std::make_unique<Node>() };
    Node *splitPtr { split.get() };
    split->horizontal = horizontal;
    split->parent = parent;
    split->shares = { 0.5, 0.5 };
    std::unique_ptr<Node> *slot { parent ? &parent->kids[IndexIn(parent, target)] : &s->roots[key] };
    std::unique_ptr<Node> old { std::move(*slot) };
    old->parent = splitPtr;
    leaf->parent = splitPtr;

    if (first)
    {
        split->kids.emplace_back(std::move(leaf));
        split->kids.emplace_back(std::move(old));
    }
    else
    {
        split->kids.emplace_back(std::move(old));
        split->kids.emplace_back(std::move(leaf));
    }

    *slot = std::move(split);
}

// Takes a window out of its tree: what's left closes the gap.
static void Untile(ToplevelRole &toplevel, bool layout = true) noexcept
{
    const auto it { s->where.find(&toplevel) };

    if (it == s->where.end())
        return;

    Node *leaf { it->second };
    s->where.erase(it);

    if (s->dropNode == leaf)
        s->dropNode = nullptr;

    Key key;

    if (!KeyOfNode(leaf, key))
        return;

    Node *parent { leaf->parent };

    if (!parent)
    {
        s->roots.erase(key);
        return;
    }

    const size_t at { IndexIn(parent, leaf) };
    parent->kids.erase(parent->kids.begin() + at);
    parent->shares.erase(parent->shares.begin() + at);

    Float64 sum { 0 };

    for (Float64 share : parent->shares)
        sum += share;

    for (Float64 &share : parent->shares)
        share /= sum;

    // A row of one is that one
    if (parent->kids.size() == 1)
    {
        std::unique_ptr<Node> only { std::move(parent->kids[0]) };
        Node *grand { parent->parent };
        only->parent = grand;

        if (s->dropNode == parent)
            s->dropNode = nullptr;

        if (grand)
            grand->kids[IndexIn(grand, parent)] = std::move(only);
        else
            s->roots[key] = std::move(only);
    }

    if (layout)
        Layout(key);
}

// Tiles a window: the whole of an empty desktop, else half of the room of the window active there.
static void Tile(ToplevelRole &toplevel, const Key &key) noexcept
{
    auto &root { s->roots[key] };

    if (!root)
    {
        root = std::make_unique<Node>();
        root->window = &toplevel;
        s->where[&toplevel] = root.get();
    }
    else
    {
        std::vector<Node*> leaves;
        Leaves(root.get(), leaves);
        Node *target { leaves.back() };

        for (ToplevelRole *candidate : { static_cast<ToplevelRole*>(seat()->activeToplevel()), s->last[key].get() })
        {
            if (!candidate || candidate == &toplevel)
                continue;

            const auto it { s->where.find(candidate) };

            if (it != s->where.end() && std::find(leaves.begin(), leaves.end(), it->second) != leaves.end())
            {
                target = it->second;
                break;
            }
        }

        const bool wide { target->rect.isEmpty() || target->rect.width() >= target->rect.height() };
        Insert(toplevel, target, wide ? Side::Right : Side::Bottom, key);
    }

    s->last[key] = &toplevel;
    Layout(key);
}

void Tiling::Check(ToplevelRole &toplevel) noexcept
{
    if (!s || !s->settings.enabled)
        return;

    const auto it { s->where.find(&toplevel) };

    if (!Tileable(toplevel))
    {
        if (it != s->where.end())
            Untile(toplevel);

        return;
    }

    const Key key { KeyOf(toplevel) };

    if (!key.first)
        return;

    if (it != s->where.end())
    {
        Key current;

        if (KeyOfNode(it->second, current) && current == key)
            return;

        Untile(toplevel);
    }

    Tile(toplevel, key);
}

void Tiling::TitleChanged(ToplevelRole &toplevel) noexcept
{
    // A window floated by a title rule may now be tiled (e.g. its title was set after it showed).
    // Tiled ones stay: their titles change all the time
    if (s && s->settings.enabled && !s->where.count(&toplevel))
        Check(toplevel);
}

void Tiling::Removed(ToplevelRole &toplevel) noexcept
{
    if (!s)
        return;

    Untile(toplevel);
}

void Tiling::Activated(ToplevelRole *toplevel) noexcept
{
    if (!s || !toplevel)
        return;

    Key key;

    if (const auto it { s->where.find(toplevel) }; it != s->where.end() && KeyOfNode(it->second, key))
        s->last[key] = toplevel;
}

// Everything again, from the windows there are.
static void Retile() noexcept
{
    s->roots.clear();
    s->where.clear();
    s->last.clear();
    s->dropNode = nullptr;

    if (!s->settings.enabled)
        return;

    // Oldest first, as they were opened
    const auto &surfaces { compositor()->surfaces() };

    for (LSurface *surface : surfaces)
        if (surface->toplevel())
            Tiling::Check(*static_cast<ToplevelRole*>(surface->toplevel()));
}

void Tiling::OutputsChanged() noexcept
{
    if (s && s->settings.enabled)
        Retile();
}

/* --------------------------- Dragging and resizing --------------------------- */

static void HidePreview() noexcept
{
    if (s->preview)
    {
        s->preview->setVisible(false);
        s->preview->setParent(nullptr);
    }
}

static void ShowPreview(LOutput *output, const SkIRect &rect) noexcept
{
    auto *out { static_cast<Output*>(output) };

    if (!out || !out->res)
        return;

    if (!s->preview)
    {
        s->preview = std::make_unique<AKRoundSolidColor>(CZAdaptiveColor(PreviewColor), CZBorderRadius(PreviewRadius));
        s->preview->setPassive();
        s->preview->layout().setPositionType(YGPositionTypeAbsolute);
    }

    s->preview->setParent(&out->res->layers[Scene::Overlay]);
    s->preview->layout().setPosition(YGEdgeLeft, rect.x() - output->pos().x());
    s->preview->layout().setPosition(YGEdgeTop, rect.y() - output->pos().y());
    s->preview->layout().setWidth(rect.width());
    s->preview->layout().setHeight(rect.height());
    s->preview->setVisible(true);
}

// Where the cursor is: over which tile, and in which part of it.
static void FindDrop() noexcept
{
    s->dropNode = nullptr;
    s->dropEmpty = false;
    s->dropKey = { nullptr, 0 };

    ToplevelRole *moving { s->moving.get() };
    LOutput *output { cursor()->output() };

    if (!moving || !output)
        return;

    Workspaces *ws { Workspaces::Of(output) };
    const UInt32 desktop { ws ? ws->desktopId(ws->current()) : 0 };

    if (desktop == 0)
        return;

    s->dropKey = { output, desktop };
    const auto root { s->roots.find(s->dropKey) };
    const Node *own { s->where.count(moving) ? s->where[moving] : nullptr };

    // A desktop without tiles: the window fills it
    if (root == s->roots.end())
    {
        s->dropEmpty = true;
        return;
    }

    const SkPoint pos { cursor()->pos() };
    std::vector<Node*> leaves;
    Leaves(root->second.get(), leaves);

    for (Node *leaf : leaves)
    {
        if (leaf == own || !leaf->rect.contains(Int32(pos.x()), Int32(pos.y())))
            continue;

        const Float32 fx { (pos.x() - leaf->rect.x()) / leaf->rect.width() };
        const Float32 fy { (pos.y() - leaf->rect.y()) / leaf->rect.height() };
        s->dropSide = fx < Edge ? Side::Left : fx > 1 - Edge ? Side::Right : fy < Edge ? Side::Top : fy > 1 - Edge ? Side::Bottom : Side::Center;
        s->dropNode = leaf;
        return;
    }
}

void Tiling::PointerMoved() noexcept
{
    if (!s || !s->settings.enabled)
        return;

    // A move or resize of a tiled window began
    if (!s->moving.get())
        for (auto *session : seat()->toplevelMoveSessions())
            if (auto *toplevel { static_cast<ToplevelRole*>(session->toplevel()) }; session->isActive() && s->where.count(toplevel))
                s->moving = toplevel;

    if (!s->resizing.get())
        for (auto *session : seat()->toplevelResizeSessions())
            if (auto *toplevel { static_cast<ToplevelRole*>(session->toplevel()) }; session->isActive() && s->where.count(toplevel))
                s->resizing = toplevel;

    if (!s->moving.get())
        return;

    // Ended without a release seen here (e.g. the window was minimized)
    if (!s->moving->moveSession().isActive())
    {
        s->moving.reset();
        HidePreview();
        LayoutAll();
        return;
    }

    FindDrop();

    if (s->dropNode)
    {
        const SkIRect g { s->dropNode->rect };
        SkIRect r;

        switch (s->dropSide)
        {
        case Side::Left:   r = SkIRect::MakeXYWH(g.x(), g.y(), g.width() / 2, g.height()); break;
        case Side::Right:  r = SkIRect::MakeXYWH(g.x() + g.width() / 2, g.y(), g.width() / 2, g.height()); break;
        case Side::Top:    r = SkIRect::MakeXYWH(g.x(), g.y(), g.width(), g.height() / 2); break;
        case Side::Bottom: r = SkIRect::MakeXYWH(g.x(), g.y() + g.height() / 2, g.width(), g.height() / 2); break;
        default:           r = SkIRect::MakeXYWH(g.x() + g.width() / 5, g.y() + g.height() / 5, g.width() * 3 / 5, g.height() * 3 / 5); break;
        }

        ShowPreview(s->dropKey.first, r);
    }
    else if (s->dropEmpty)
    {
        LOutput *output { s->dropKey.first };
        ShowPreview(output, SkIRect::MakePtSize(output->pos() + output->availableGeometry().topLeft(), output->availableGeometry().size()));
    }
    else
        HidePreview();
}

static void MoveEnded(ToplevelRole &toplevel) noexcept
{
    FindDrop();
    HidePreview();
    s->moving.reset();

    Key from { nullptr, 0 };
    const auto it { s->where.find(&toplevel) };

    if (it == s->where.end() || !KeyOfNode(it->second, from))
        return;

    if (s->dropNode && s->dropSide == Side::Center)
    {
        // Onto the middle of another tile: both windows swap places
        ToplevelRole *other { s->dropNode->window.get() };
        s->dropNode->window = &toplevel;
        it->second->window = other;

        if (other)
            s->where[other] = it->second;

        s->where[&toplevel] = s->dropNode;
    }
    else if (s->dropNode)
    {
        Node *target { s->dropNode };
        const Side side { s->dropSide };
        const Key to { s->dropKey };
        Untile(toplevel, false);

        // Its tree may have been reshaped around the target: found again by its window
        if (ToplevelRole *anchor { target == s->dropNode || s->dropNode ? target->window.get() : nullptr }; anchor && s->where.count(anchor))
            Insert(toplevel, s->where[anchor], side, to);
        else
            Tile(toplevel, to);

        toplevel.desktopId = to.second;
    }
    else if (s->dropEmpty)
    {
        Untile(toplevel, false);
        toplevel.desktopId = s->dropKey.second;
        Tile(toplevel, s->dropKey);
    }

    s->dropNode = nullptr;
    Tiling::LayoutAll();
}

// A tiled window was resized by hand: the line it shares with its neighbour moves.
static void ResizeEnded(ToplevelRole &toplevel) noexcept
{
    s->resizing.reset();
    const auto it { s->where.find(&toplevel) };
    Key key;

    if (it == s->where.end() || !toplevel.surface() || toplevel.isMaximized() || toplevel.isFullscreen() || !KeyOfNode(it->second, key))
        return;

    Node *leaf { it->second };
    const SkIRect was { Inner(leaf->rect, GapOf(s->roots[key].get())) };
    const SkIPoint pos { toplevel.surface()->pos() };
    const SkISize size { toplevel.windowGeometry().width(), toplevel.windowGeometry().height() + toplevel.titlebarHeight() };
    const SkIRect now { SkIRect::MakePtSize(pos, size) };

    const struct { Int32 delta; bool horizontal, forward; } edges[] {
        { now.left() - was.left(), true, false },
        { now.right() - was.right(), true, true },
        { now.top() - was.top(), false, false },
        { now.bottom() - was.bottom(), false, true },
    };

    for (const auto &edge : edges)
    {
        if (std::abs(edge.delta) < 2)
            continue;

        // The nearest row (or column) in which this tile has a neighbour on that side
        for (Node *node { leaf }; node->parent; node = node->parent)
        {
            Node *parent { node->parent };
            const size_t at { IndexIn(parent, node) };

            if (parent->horizontal != edge.horizontal || (edge.forward ? at + 1 >= parent->kids.size() : at == 0))
                continue;

            const size_t other { edge.forward ? at + 1 : at - 1 };
            const Float64 total { Float64(edge.horizontal ? parent->rect.width() : parent->rect.height()) };

            if (total <= 0)
                break;

            const Float64 change { (edge.forward ? edge.delta : -edge.delta) / total };
            const Float64 a { std::max(MinShare, parent->shares[at] + change) };
            const Float64 b { std::max(MinShare, parent->shares[other] - change) };
            const Float64 both { parent->shares[at] + parent->shares[other] };
            parent->shares[at] = both * a / (a + b);
            parent->shares[other] = both * b / (a + b);
            break;
        }
    }

    Layout(key);
}

void Tiling::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    if (!s || e.pressed || e.button != BTN_LEFT || (!s->moving.get() && !s->resizing.get()))
        return;

    // Once the release was handled: the sessions are stopped by then
    CZTimer::OneShot(0, [](CZTimer *) {
        if (!s)
            return;

        if (ToplevelRole *moving { s->moving.get() }; moving && !moving->moveSession().isActive())
            MoveEnded(*moving);

        if (ToplevelRole *resizing { s->resizing.get() }; resizing && !resizing->resizeSession().isActive())
            ResizeEnded(*resizing);
    });
}

/* --------------------------------- Settings --------------------------------- */

static void Apply() noexcept
{
    const bool was { s->settings.enabled };
    s->settings = Load();

    if (s->settings.enabled)
        Retile(); // Rules may have changed: every window is decided again
    else if (was)
    {
        // Off: the windows stay where they are, free again
        s->roots.clear();
        s->where.clear();
        s->last.clear();
        s->dropNode = nullptr;
    }
}

bool Tiling::Enabled() noexcept
{
    return s && s->settings.enabled;
}

bool Tiling::Tiled(ToplevelRole &toplevel) noexcept
{
    return s && s->settings.enabled && s->where.count(&toplevel);
}

void Tiling::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = Load();
    s->settle.setCallback([](CZTimer *) {
        if (s && s->settings.enabled && !s->moving.get() && !s->resizing.get())
            for (const auto &[key, root] : s->roots)
                Layout(key, false);
    });

    // Changes: the file may be renamed into place, watch the directory
    const auto dir { ConfigDir() };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const int fd { inotify_init1(IN_NONBLOCK | IN_CLOEXEC) };

    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0)
    {
        if (fd >= 0)
            close(fd);

        Log(CZWarning, CZLN, "Can't watch {}: tiling settings apply on restart only", dir.string());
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

                if (ev->len > 0 && std::string(ev->name) == "tiling.conf")
                    changed = true;

                p += sizeof(inotify_event) + ev->len;
            }

        if (changed && s)
            Apply();
    });
}

void Tiling::Clear() noexcept
{
    s.reset();
}
