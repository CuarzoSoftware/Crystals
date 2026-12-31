#ifndef SCREENRECORDER_H
#define SCREENRECORDER_H

#include <Core/Types.h>
#include <Capture/Screenshot.h>
#include <CZ/skia/core/SkRect.h>
#include <filesystem>
#include <functional>
#include <sys/types.h>
#include <string>

class Output;

/**
 * @brief Screen recordings: a screen or a portion of it, like macOS's (⇧⌘5, cz-screencapture -v).
 *
 * Recorded by cz-screenrecord (see tools/cz-screenrecord), a client of ext-image-copy-capture-v1:
 * the compositor only copies what changed into its buffers on the GPU (with the cursor), it encodes
 * them (on the GPU when it can, in a QuickTime movie: "Screen Recording <date> at <time>.mov"), with
 * the default microphone if asked. The compositor reads nothing back but the first frame (for the
 * thumbnail); clicks, if shown, are circles drawn on screen.
 *
 * Stopped with Stop() (cz-screenrecord gets SIGINT, finishes the movie and exits): ⌃⌘Esc, the
 * toolbar's stop button (⇧⌘5), Firmament's stop button in the menu bar (CaptureBus'
 * StopRecording()), `cz-screencapture` (on its duration, or Ctrl+C), or once its output goes away.
 * The floating thumbnail is shown once saved, if enabled.
 */
namespace ScreenRecorder
{
    struct Request
    {
        std::string output {};               ///< The output to record (its name). Empty: the cursor's
        SkIRect rect {};                  ///< A portion of it (global coordinates). Empty: all of it
        bool audio { false };             ///< The default microphone
        Int32 fps { 30 };                 ///< At most this many frames per second (0: the screen's refresh rate)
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

    /// Whether @p pid is the cz-screenrecord started here (see CaptureManager).
    bool IsRecorder(pid_t pid) noexcept;

    /// Called with every pointer button event (clicks are shown).
    void PointerButton(bool pressed) noexcept;

    /// Called by Output::paintGL() once the frame is rendered (the first one is read for the thumbnail).
    void Capture(Output &output) noexcept;

    /// Whether @p output is recorded (it must be painted, never presented directly).
    bool Pending(Output &output) noexcept;

    /// The output went away (see Output::uninitializeGL()): the recorder saves the movie and exits.
    void OutputRemoved(Output &output) noexcept;

    /// Stops and waits for the movie to be saved (see Crystals' uninitialization).
    void Clear() noexcept;
}

#endif // SCREENRECORDER_H
