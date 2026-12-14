#ifndef CAPTUREBUS_H
#define CAPTUREBUS_H

/**
 * @brief Screenshots and screen recordings through the session bus (used by cz-screencapture).
 *
 * On /org/cuarzo/Crystals (the name org.cuarzo.Crystals, see ShellBus), interface
 * org.cuarzo.Crystals.Screenshot, for the session's user's processes only:
 *
 * - Capture(a{sv} options) → as paths: takes a screenshot or records the screen, and answers once
 *   done (interactive ones once the user is done): the files saved (none for the clipboard). Errors:
 *   org.cuarzo.Crystals.Screenshot.Cancelled (closed without capturing), .Failed. Options (all
 *   optional):
 *   - mode (s): "screen" (the default), "rect", "window", "interactive" (like ⇧⌘4), "toolbar"
 *     (like ⇧⌘5), "video".
 *   - screens (as): screen and video: these screens (names, see ListScreens). Default: all of them
 *     (video: the one with the cursor).
 *   - rect (iiii): rect and video: x, y, width, height (global coordinates).
 *   - window (s): window: its id (see ListWindows).
 *   - start (s): interactive: "selection" (the default) or "window". selection_only (b),
 *     window_only (b): no switching between them. Toolbar: the mode it starts in: "selection",
 *     "window", "screen" or "video" (recording a portion); default: the last one used.
 *   - clipboard (b), files (as), type (s), shadow (b), cursor (b), sound (b), thumbnail (b),
 *     open (b), open_with (s): see Screenshot::Request.
 *   - duration (u, seconds), audio (b), clicks (b): video, see ScreenRecorder::Request.
 * - StopRecording(): stops the screen recording.
 * - IsRecording() → b: whether the screen is being recorded (Firmament's stop button).
 * - Cancel(): closes the interactive interface (its Capture call gets Cancelled).
 * - ListScreens() → a(s(iiii)d): name, rect (global coordinates), scale.
 * - ListWindows() → a(sss(iiii)): id, app id, title, rect (global coordinates).
 *
 * Emits RecordingChanged(b recording).
 */
namespace CaptureBus
{
    /// Once ShellBus is connected (see Crystals' initialization).
    void Init() noexcept;
    void Clear() noexcept;

    void EmitRecordingChanged(bool recording) noexcept;
}

#endif // CAPTUREBUS_H
