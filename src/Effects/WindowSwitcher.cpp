#include <Effects/WindowSwitcher.h>
#include <Core/Crystals.h>
#include <Roles/ToplevelRole.h>
#include <Seat/Output.h>
#include <Scene/Scene.h>
#include <Louvre/Louvre.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LSeat.h>
#include <CZ/AssetBroker/ABCore.h>
#include <CZ/AssetBroker/ABIconKey.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>

// Metrics (logical px), after macOS's app switcher.
static constexpr Int32 IconSizes[] { 96, 64, 48 };
static constexpr Int32 TileGap { 4 };
static constexpr Int32 PadX { 14 }, PadTop { 14 }, PadBottom { 12 };
static constexpr Int32 TitleGap { 8 }, TitleHeight { 18 };
static constexpr Int32 Radius { 26 };
static constexpr SkScalar TitleFontSize { 13.f };
static constexpr size_t TitleMaxChars { 64 };
static constexpr SkScalar MinimizedOpacity { 0.45f };
static constexpr SkScalar ShadowRadius { 30.f };
static constexpr Int32 ShadowOffsetY { 8 };

// Vibrancy: the backdrop blurred, saturated and under a translucent tint per color scheme (the
// values of Marco's MBlurMaterial::Popover, the macOS material of panels like this one)
static constexpr SkScalar BlurRadius { 24.f };
static constexpr SkScalar BlurSaturation { 1.8f };
static constexpr SkColor BlurTintLight { 0xB8EDEDED };
static constexpr SkColor BlurTintDark { 0xB3242424 };
static constexpr SkColor ShadowColor { 0x73000000 };

// The dock's icons: its theme first (see Shelf's DOCK_ICON_THEME), then any
static constexpr const char *IconTheme { "WhiteSur-light" };

// A tile is its icon plus a margin of 1/12 of it on each side, rounded by 20%.
static constexpr Int32 TileSize(Int32 icon) noexcept { return icon + 2 * (icon / 12); }
static constexpr Int32 TileRadius(Int32 icon) noexcept { return TileSize(icon) / 5; }

// Most recently activated first (see Activated())
static std::vector<CZWeak<ToplevelRole>> s_recent;

static bool Listed(LSurface *surface) noexcept
{
    if (!surface || !surface->toplevel() || surface->parent())
        return false;

    return surface->mapped() || surface->toplevel()->isMinimized();
}

// The window a child window (dialog) belongs to, the one listed
static ToplevelRole *Root(LToplevelRole *toplevel) noexcept
{
    if (!toplevel || !toplevel->surface())
        return static_cast<ToplevelRole*>(toplevel);

    LSurface *surface { toplevel->surface() };

    while (surface->parent() && surface->parent()->toplevel())
        surface = surface->parent();

    return static_cast<ToplevelRole*>(surface->toplevel());
}

WindowSwitcher::Tile::Tile(AKNode *parent) noexcept :
    back(CZAdaptiveColor(0), CZBorderRadius(0), parent)
{
    back.setPassive();
    back.layout().setAlignItems(YGAlignCenter);
    back.layout().setJustifyContent(YGJustifyCenter);
    icon.setPassive();
}

WindowSwitcher::WindowSwitcher() noexcept :
    AKContainer(YGFlexDirectionColumn, false),
    m_blur(this),
    m_shadow(ShadowRadius, SkIPoint::Make(0, ShadowOffsetY), ShadowColor, false, this)
{
    // Clicks are taken from the pointer (see PointerButton()), not by the nodes.
    setPassive();
    m_row.setPassive();
    m_titleBox.setPassive();
    m_title.setPassive();

    layout().setPositionType(YGPositionTypeAbsolute);
    layout().setAlignItems(YGAlignCenter);
    layout().setPadding(YGEdgeLeft, PadX);
    layout().setPadding(YGEdgeRight, PadX);
    layout().setPadding(YGEdgeTop, PadTop);
    layout().setPadding(YGEdgeBottom, PadBottom);
    layout().setGap(YGGutterRow, TitleGap);

    m_row.layout().setGap(YGGutterColumn, TileGap);

    m_shadow.setBorderRadius(CZBorderRadius(Radius));
    m_blur.setBlurRadius(BlurRadius);
    m_blur.setMaterial(CZColorScheme::Light, { BlurSaturation, SkColor4f::FromColor(BlurTintLight) });
    m_blur.setMaterial(CZColorScheme::Dark,  { BlurSaturation, SkColor4f::FromColor(BlurTintDark) });
    m_border.setBorderRadius(CZBorderRadius(Radius));
    m_border.setPassive();
    m_border.setStrokeWidth(1);
    m_border.layout().setPositionType(YGPositionTypeAbsolute);
    m_border.layout().setPosition(YGEdgeLeft, 0);
    m_border.layout().setPosition(YGEdgeTop, 0);

    m_titleBox.layout().setHeight(TitleHeight);
    m_titleBox.layout().setAlignItems(YGAlignCenter);
    m_titleBox.layout().setJustifyContent(YGJustifyCenter);

    m_title.setFontSize(TitleFontSize);
    m_title.setFontStyle(SkFontStyle(SkFontStyle::kMedium_Weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));

    m_showTimer.setCallback([this](CZTimer*){ present(); });
}

WindowSwitcher &WindowSwitcher::Get() noexcept
{
    static WindowSwitcher *switcher { new WindowSwitcher() };
    return *switcher;
}

bool WindowSwitcher::Active() noexcept
{
    return Get().m_active;
}

void WindowSwitcher::Cancel() noexcept
{
    if (Get().m_active)
        Get().end();
}

void WindowSwitcher::Activated(ToplevelRole *toplevel) noexcept
{
    // A dialog: its parent is the one used
    toplevel = Root(toplevel);
    std::erase_if(s_recent, [toplevel](const auto &w){ return !w.get() || w.get() == toplevel; });

    if (toplevel)
        s_recent.insert(s_recent.begin(), CZWeak<ToplevelRole>(toplevel));
}

bool WindowSwitcher::begin(Int32 step) noexcept
{
    m_windows.clear();

    // The recently used ones first, then those never activated (in stacking order, topmost first)
    std::erase_if(s_recent, [](const auto &w){ return !w.get(); });

    for (const auto &w : s_recent)
        if (Listed(w->surface()))
            m_windows.emplace_back(w);

    const auto &surfaces { compositor()->surfaces() };

    for (auto it = surfaces.rbegin(); it != surfaces.rend(); it++)
    {
        if (!Listed(*it))
            continue;

        auto *toplevel { static_cast<ToplevelRole*>((*it)->toplevel()) };

        if (std::none_of(m_windows.begin(), m_windows.end(), [toplevel](const auto &w){ return w.get() == toplevel; }))
            m_windows.emplace_back(toplevel);
    }

    if (m_windows.empty())
        return false;

    // From the active window (the first one, being the last activated): without one (e.g. the
    // desktop is the active "app") the first step lands on the most recent window itself
    const Int64 count { Int64(m_windows.size()) };
    const Int64 from { Root(seat()->activeToplevel()) == m_windows.front().get() ? 0 : -(step > 0 ? 1 : 0) };
    m_selected = size_t((((from + step) % count) + count) % count);
    m_active = true;
    m_showTimer.start(ShowDelayMs);
    return true;
}

void WindowSwitcher::step(Int32 step) noexcept
{
    if (m_windows.empty())
        return;

    const Int64 count { Int64(m_windows.size()) };
    m_selected = size_t((((Int64(m_selected) + step) % count) + count) % count);

    if (m_shown)
        updateSelection();
}

void WindowSwitcher::commit() noexcept
{
    CZWeak<ToplevelRole> chosen;

    if (m_selected < m_windows.size())
        chosen = m_windows[m_selected];

    end();

    if (!chosen.get() || !chosen->surface())
        return;

    if (chosen->isMinimized())
        chosen->setMinimized(false);

    // Like from the dock: its workspace is shown, Exposé and Show Desktop are left for it
    chosen->activateRequest();
    chosen->surface()->raise();
}

void WindowSwitcher::end() noexcept
{
    m_showTimer.stop();
    m_active = false;
    m_windows.clear();

    if (!m_shown)
        return;

    m_shown = false;
    m_tiles.clear();
    setVisible(false);
    setParent(nullptr);
}

void WindowSwitcher::present() noexcept
{
    auto *output { static_cast<Output*>(CZ::cursor()->output()) };

    if (!m_active || !output || !output->res)
        return;

    // Windows that went away meanwhile
    CZWeak<ToplevelRole> selected;

    if (m_selected < m_windows.size())
        selected = m_windows[m_selected];

    std::erase_if(m_windows, [](const auto &w){ return !w.get() || !Listed(w->surface()); });

    if (m_windows.empty())
    {
        end();
        return;
    }

    const auto it { std::find_if(m_windows.begin(), m_windows.end(), [&selected](const auto &w){ return w.get() == selected.get(); }) };
    m_selected = it == m_windows.end() ? 0 : size_t(it - m_windows.begin());

    // The largest icons that fit
    const Int32 count { Int32(m_windows.size()) };
    const Int32 available { Int32(output->rect().width() * MaxWidth) - 2 * PadX };
    m_iconSize = IconSizes[std::size(IconSizes) - 1];

    for (Int32 size : IconSizes)
    {
        if (count * TileSize(size) + (count - 1) * TileGap <= available)
        {
            m_iconSize = size;
            break;
        }
    }

    const Int32 tile { TileSize(m_iconSize) };
    const Int32 rowWidth { count * tile + (count - 1) * TileGap };
    const Int32 width { rowWidth + 2 * PadX };
    const Int32 height { PadTop + tile + TitleGap + TitleHeight + PadBottom };
    const Int32 pixels { Int32(std::ceil(m_iconSize * output->scale())) };

    m_dark = GetCompositor()->colorScheme() == CZColorScheme::Dark;
    m_tiles.clear();

    for (const auto &window : m_windows)
    {
        auto &t { m_tiles.emplace_back(std::make_unique<Tile>(&m_row)) };
        t->back.layout().setWidth(tile);
        t->back.layout().setHeight(tile);
        t->back.setBorderRadius(CZBorderRadius(TileRadius(m_iconSize)));
        t->icon.layout().setWidth(m_iconSize);
        t->icon.layout().setHeight(m_iconSize);

        // The app's icon (its .desktop entry's), else one named after its id, else a generic one
        ABIconKey key;
        key.appId = window->appId();
        key.names = { window->appId(), "application-x-executable", "application-default-icon" };
        key.themes = { IconTheme, "" };
        key.size = m_iconSize;
        key.scale = std::max(1, Int32(std::ceil(output->scale())));
        t->icon.setImage(GetCompositor()->assetBroker->icon(key, { pixels, pixels }));
        t->icon.setOpacity(window->isMinimized() ? MinimizedOpacity : 1.f);
    }

    m_titleBox.layout().setWidth(rowWidth);
    m_title.setTextColor(CZAdaptiveColor(m_dark ? SkColor(0xFFFFFFFF) : SkColor(0xFF1D1D1F)));
    updateSelection();

    // Centered on the output (its overlay layer)
    const Int32 x { (output->rect().width() - width) / 2 };
    const Int32 y { (output->rect().height() - height) / 2 };
    m_rect = SkIRect::MakeXYWH(output->rect().x() + x, output->rect().y() + y, width, height);

    m_border.layout().setWidth(width);
    m_border.layout().setHeight(height);
    m_border.setStrokeColor(CZAdaptiveColor(m_dark ? SkColor(0x29FFFFFF) : SkColor(0x1F000000)));
    layout().setWidth(width);
    layout().setHeight(height);
    layout().setPosition(YGEdgeLeft, x);
    layout().setPosition(YGEdgeTop, y);
    m_blur.setRoundRectClip(CZRRect(SkIRect::MakeWH(width, height), Radius, Radius, Radius, Radius));
    m_blur.setColorScheme(m_dark ? CZColorScheme::Dark : CZColorScheme::Light);

    setParent(&output->res->layers[Scene::Overlay]);
    setVisible(true);
    m_shown = true;
}

void WindowSwitcher::updateSelection() noexcept
{
    const SkColor picked { m_dark ? SkColor(0x2EFFFFFF) : SkColor(0x1F000000) };

    for (size_t i = 0; i < m_tiles.size(); i++)
        m_tiles[i]->back.setBackgroundColor(CZAdaptiveColor(i == m_selected ? picked : SkColor(0x00000000)));

    std::string title;

    if (m_selected < m_windows.size() && m_windows[m_selected].get())
        title = m_windows[m_selected]->title().empty() ? m_windows[m_selected]->appId() : m_windows[m_selected]->title();

    // Shortened to a line (whole UTF-8 characters)
    size_t chars { 0 }, bytes { 0 };

    while (bytes < title.size() && chars < TitleMaxChars)
    {
        bytes++;

        while (bytes < title.size() && (static_cast<unsigned char>(title[bytes]) & 0xC0) == 0x80)
            bytes++;

        chars++;
    }

    if (bytes < title.size())
        title = title.substr(0, bytes) + "…";

    m_title.setText(title);
}

Int32 WindowSwitcher::tileAt(SkPoint pos) const noexcept
{
    const Int32 tile { TileSize(m_iconSize) };
    const Int32 x { Int32(pos.x()) - m_rect.x() - PadX };
    const Int32 y { Int32(pos.y()) - m_rect.y() - PadTop };

    if (x < 0 || y < 0 || y >= tile)
        return -1;

    const Int32 index { x / (tile + TileGap) };

    if (index >= Int32(m_tiles.size()) || x - index * (tile + TileGap) >= tile)
        return -1;

    return index;
}

bool WindowSwitcher::KeyEvent(const CZKeyboardKeyEvent &e) noexcept
{
    WindowSwitcher &s { Get() };
    const auto *keyboard { seat()->keyboard() };
    const bool isAlt { e.code == KEY_LEFTALT || e.code == KEY_RIGHTALT };
    const bool isShift { e.code == KEY_LEFTSHIFT || e.code == KEY_RIGHTSHIFT };
    const bool shift { keyboard->isKeyCodePressed(KEY_LEFTSHIFT) || keyboard->isKeyCodePressed(KEY_RIGHTSHIFT) };

    // The release of a taken press is taken too (also once it ended). A press that reaches the
    // clients makes them get its release
    if (!e.isPressed)
    {
        if (s.m_takenKeys.erase(e.code))
            return true;
    }
    else if (!e.isRepeat)
        s.m_takenKeys.erase(e.code);

    if (s.m_active)
    {
        // Alt released (both of them): the selected window is activated. Clients get the release
        if (isAlt && !e.isPressed)
        {
            const UInt32 other { e.code == KEY_LEFTALT ? UInt32(KEY_RIGHTALT) : UInt32(KEY_LEFTALT) };

            if (!keyboard->isKeyCodePressed(other))
                s.commit();

            return false;
        }

        // Modifiers stay in sync for clients
        if (isAlt || isShift)
            return false;

        // Released keys pressed before it began: the clients got the press, so the release too
        // (else they'd repeat it)
        if (!e.isPressed)
            return false;

        switch (e.code)
        {
        case KEY_TAB:
            s.step(shift ? -1 : 1);
            break;
        case KEY_RIGHT:
            s.step(1);
            break;
        case KEY_LEFT:
            s.step(-1);
            break;
        case KEY_ESC:
            s.end();
            break;
        default:
            break;
        }

        // No other press reaches clients meanwhile
        s.m_takenKeys.insert(e.code);
        return true;
    }

    if (e.code != KEY_TAB || !e.isPressed || e.isRepeat)
        return false;

    const bool alt { keyboard->isKeyCodePressed(KEY_LEFTALT) || keyboard->isKeyCodePressed(KEY_RIGHTALT) };
    const bool others { keyboard->isKeyCodePressed(KEY_LEFTCTRL) || keyboard->isKeyCodePressed(KEY_RIGHTCTRL) ||
                        keyboard->isKeyCodePressed(KEY_LEFTMETA) || keyboard->isKeyCodePressed(KEY_RIGHTMETA) };

    if (!alt || others)
        return false;

    // Taken even without windows: Alt+Tab is never a client's
    s.begin(shift ? -1 : 1);
    s.m_takenKeys.insert(KEY_TAB);
    return true;
}

bool WindowSwitcher::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    WindowSwitcher &s { Get() };

    if (!e.pressed)
    {
        if (!s.m_buttonTaken)
            return false;

        s.m_buttonTaken = false;
        return true;
    }

    if (!s.m_active || !s.m_shown)
        return false;

    s.m_buttonTaken = true;

    if (e.button != BTN_LEFT)
        return true;

    // An icon: that window. Elsewhere in the strip: nothing. Outside: everything stays as it was
    if (const Int32 index { s.tileAt(CZ::cursor()->pos()) }; index >= 0)
    {
        s.m_selected = size_t(index);
        s.commit();
    }
    else if (!s.m_rect.contains(Int32(CZ::cursor()->pos().x()), Int32(CZ::cursor()->pos().y())))
        s.end();

    return true;
}
