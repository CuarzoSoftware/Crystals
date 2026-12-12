#ifndef CAPTUREUI_H
#define CAPTUREUI_H

#include <Core/Types.h>
#include <Capture/Screenshot.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <functional>
#include <optional>

/**
 * @brief The interactive screenshot and screen recording interface, like macOS's.
 *
 * Shortcuts (Super is ⌘, see ShortcutKey()):
 * - ⇧⌘3, Print Screen: every screen, each to its own file.
 * - ⇧⌘4: drag to select a portion (the coordinates follow the crosshair, then its size). While
 *   dragging: Space held moves the selection, Shift locks one of its sides, Option resizes it from
 *   its center. Space (before dragging) switches to windows: the one under the pointer is
 *   highlighted, a click captures it (Option-click: without its shadow). Escape cancels.
 * - ⇧⌘5: the toolbar: capture the entire screen (click a screen, or Capture: all of them), a window,
 *   a portion (resizable and movable, the last one remembered), record the entire screen or a
 *   portion, Options (where to save, a timer, the microphone, the floating thumbnail, the mouse
 *   pointer or clicks). Return captures, Escape closes it. While recording it shows a stop button.
 * - Holding Control with any of those (or when clicking or releasing the selection): to the
 *   clipboard instead.
 * - ⌃⌘Esc: stops the screen recording.
 *
 * While it's shown it takes the pointer and the keyboard (keys pressed meanwhile never reach
 * clients). Its nodes live in the scene's capture container, above everything, hidden while the
 * screens are captured (see Screenshot).
 */
class CaptureUI
{
public:
    enum class Mode { Screen, Window, Selection, RecordScreen, RecordSelection };

    struct Options
    {
        enum class Start { Selection, Window, Toolbar };
        Start start { Start::Selection };
        bool selectionOnly { false };   ///< No switching to windows (cz-screencapture -s)
        bool windowOnly { false };      ///< Windows only (cz-screencapture -w)
        bool clipboard { false };       ///< Control held with the shortcut: to the clipboard

        /// Toolbar: the mode it starts in (default: the last one used)
        std::optional<CaptureUI::Mode> toolbarMode {};

        /// Screenshots made like this one (destination, files, format...), instead of from the
        /// settings (cz-screencapture). Its kind, rect and window are set by the interface.
        std::optional<Screenshot::Request> request {};

        /// Recordings: their file, from cz-screencapture (empty: from the settings).
        std::filesystem::path recordingFile {};

        /// Called with the result of what's captured or recorded (main thread). Not called if it's
        /// closed without capturing anything: cancelled is.
        std::function<void(const Screenshot::Result &)> done {};
        std::function<void()> cancelled {};
    };

    /// Shows it (another one shown is cancelled first).
    static void Begin(Options options) noexcept;

    /// Closes it (cancelled).
    static void Cancel() noexcept;

    static bool Active() noexcept;

    /**
     * @brief The screenshot shortcuts (see the description). Returns whether it took the key event
     *        (their releases too). Main thread, any time.
     */
    static bool ShortcutKey(const CZKeyboardKeyEvent &e) noexcept;

    /// While active: every key event. Returns whether it took it.
    static bool KeyEvent(const CZKeyboardKeyEvent &e) noexcept;

    /// While active: the cursor moved to @p pos (global). Returns whether it took the event.
    static bool PointerMove(SkPoint pos) noexcept;

    /// While active: a pointer button. Returns whether it took it.
    static bool PointerButton(const CZPointerButtonEvent &e) noexcept;

    /// Recording started or stopped (the toolbar's stop button).
    static void RecordingChanged() noexcept;

    static void Clear() noexcept;
};

#endif // CAPTUREUI_H
