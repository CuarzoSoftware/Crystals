#ifndef WINDOWSWITCHER_H
#define WINDOWSWITCHER_H

#include <Core/Types.h>
#include <Core/CZTimer.h>
#include <Core/CZWeak.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKImage.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKText.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <AK/Effects/AKBackgroundBoxShadowEffect.h>
#include <memory>
#include <set>
#include <vector>

/**
 * @brief The window switcher (Alt+Tab): a strip of app icons, one per window, shown in the middle
 *        of the output with the cursor while Alt is held.
 *
 * - Alt+Tab selects the window used before the active one (a quick tap swaps between two windows:
 *   the strip is only shown after ShowDelayMs). Tab or Right: the next one, Shift+Tab or Left: the
 *   one before, wrapping around.
 * - Releasing Alt activates the selected window (unminimized and its workspace shown if needed,
 *   like from the dock). Escape, or a click outside the strip, leaves everything as it was.
 * - Clicking an icon activates that window right away.
 *
 * Windows of every workspace and output are listed, most recently activated first (see Activated()),
 * minimized ones faded. Child windows (dialogs) aren't: they come with their parent.
 *
 * The icons are 96 px, or 64 or 48 when the strip wouldn't fit in MaxWidth of the output. The
 * selected window's title (its app id without one) is shown below them.
 */
class WindowSwitcher final : public AKContainer
{
public:
    /// Held this long before the strip shows: a quick Alt+Tab switches without it.
    static constexpr UInt32 ShowDelayMs { 150 };

    /// Widest strip, as a fraction of the output's width.
    static constexpr Float32 MaxWidth { 0.8f };

    /// Alt+Tab and, while switching, every other key. Returns `true` if the key was taken.
    static bool KeyEvent(const CZKeyboardKeyEvent &e) noexcept;

    /// Clicks while the strip is shown. Returns `true` if taken.
    static bool PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// A window was activated: it's the most recently used one.
    static void Activated(ToplevelRole *toplevel) noexcept;

    /// Whether a window is being chosen (the strip may not be shown yet).
    static bool Active() noexcept;

    /// Ends it, leaving everything as it was (e.g. the session is being locked).
    static void Cancel() noexcept;

private:
    WindowSwitcher() noexcept;
    static WindowSwitcher &Get() noexcept;

    struct Tile
    {
        Tile(AKNode *parent) noexcept;
        AKRoundSolidColor back;
        AKImage icon { &back };
    };

    /// Lists the windows and selects the one @p step away from the active one. `false` without windows.
    bool begin(Int32 step) noexcept;
    void step(Int32 step) noexcept;
    void commit() noexcept;
    void end() noexcept;

    /// Builds the strip for the listed windows and shows it on the output with the cursor.
    void present() noexcept;
    void updateSelection() noexcept;
    Int32 tileAt(SkPoint pos) const noexcept;

    AKBackgroundBlurEffect m_blur;
    AKBackgroundBoxShadowEffect m_shadow;
    AKContainer m_row { YGFlexDirectionRow, false, this };
    AKContainer m_titleBox { YGFlexDirectionRow, false, this };
    AKText m_title { "", &m_titleBox };
    AKRoundSolidColor m_border { CZAdaptiveColor(0x00000000), CZBorderRadius(0), this }; // A hairline around the strip, over its content (its last child)
    std::vector<std::unique_ptr<Tile>> m_tiles;

    std::vector<CZWeak<ToplevelRole>> m_windows; // Being chosen from, in order
    size_t m_selected { 0 };
    bool m_active { false }, m_shown { false }, m_dark { false };
    Int32 m_iconSize { 96 };
    SkIRect m_rect {};                           // The strip, global coordinates (while shown)
    std::set<UInt32> m_takenKeys;                // Taken presses: their releases are taken too
    bool m_buttonTaken { false };                // A press was taken: its release too

    CZTimer m_showTimer;
};

#endif // WINDOWSWITCHER_H
