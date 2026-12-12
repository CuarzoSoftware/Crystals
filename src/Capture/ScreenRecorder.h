#ifndef SCREENRECORDER_H
#define SCREENRECORDER_H

#include <Core/Types.h>
#include <Capture/Screenshot.h>
#include <CZ/skia/core/SkRect.h>
#include <filesystem>
#include <functional>
#include <string>

class Output;

/**
 * @brief Screen recordings: a screen or a portion of it, like macOS's (⇧⌘5, cz-screencapture -v).
 *
 * The frames of the output recorded are read while it's recorded (see Output::paintGL(): it's
 * never presented directly meanwhile, and its cursor is drawn by the compositor so that its
 * movements repaint it), with the cursor drawn on them (and clicks, if shown), and written at a
 * constant rate (the last one again until it changes) to `ffmpeg`, which encodes them (H.264, in a
 * QuickTime movie: "Screen Recording <date> at <time>.mov"), with the default microphone if asked.
 *
 * Stopped with Stop(): ⌃⌘Esc, the toolbar's stop button (⇧⌘5), `cz-screencapture` (on its
 * duration, or Ctrl+C), or once its output goes away. The floating thumbnail is shown then (its
 * first frame), if enabled.
 */
namespace ScreenRecorder
{
    struct Request
    {
        std::string output {};               ///< The output to record (its name). Empty: the cursor's
        SkIRect rect {};                  ///< A portion of it (global coordinates). Empty: all of it
        bool audio { false };             ///< The default microphone
        bool clicks { false };            ///< Mouse clicks shown
        bool cursor { true };             ///< The mouse pointer shown
        std::filesystem::path file {};       ///< Empty: from the settings (folder, name)
        UInt32 maxSeconds { 0 };          ///< Stopped after that long (0: until Stop())
        bool thumbnail { false };         ///< The floating thumbnail once done
        bool open { false };              ///< Opened once done
        std::string openWith {};             ///< A desktop entry id, empty: the default app

        /// Called once saved (or failed), main thread.
        std::function<void(const Screenshot::Result &)> done {};
    };

    /// A request from the settings (destination, thumbnail, audio, clicks).
    Request FromSettings() noexcept;

    /// Starts recording. False (and done called) if it can't (already recording, no such output).
    bool Start(Request request) noexcept;

    /// Stops recording: the movie is finished and saved.
    void Stop() noexcept;

    bool Active() noexcept;

    /// Called with every pointer button event (clicks are shown).
    void PointerButton(bool pressed) noexcept;

    /// Called by Output::paintGL() once the frame is rendered.
    void Capture(Output &output) noexcept;

    /// Whether @p output is recorded (it must be painted, never presented directly).
    bool Pending(Output &output) noexcept;

    /// The output went away (see Output::uninitializeGL()).
    void OutputRemoved(Output &output) noexcept;

    /// Stops and waits for the movie to be saved (see Crystals' uninitialization).
    void Clear() noexcept;
}

#endif // SCREENRECORDER_H
