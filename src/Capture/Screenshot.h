#ifndef SCREENSHOT_H
#define SCREENSHOT_H

#include <Core/Types.h>
#include <Core/CZWeak.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkRect.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Output;

/**
 * @brief Screenshots: the screens, a portion of them or a window, as shown, like macOS's.
 *
 * A capture (Take()) is taken from the next frame of each output involved: the capture interface
 * (the selection, the toolbar, the floating thumbnail, see CaptureUI) is hidden for it, and those
 * outputs are never presented directly meanwhile (see Output::paintGL()). Windows are rendered
 * alone (see Snapshot::Toplevel()), with their shadow or not.
 *
 * Images are composed and encoded in a thread, then delivered on the main thread: written to files
 * (see CaptureSettings for where, named "Screenshot <date> at <time>.png"), put on the clipboard
 * (PNG), or opened with the default app. With the floating thumbnail (see FloatingThumbnail), the
 * file is written once it goes away.
 */
namespace Screenshot
{
    enum class Kind
    {
        Screens,  ///< Each output, as a separate image
        Rect,     ///< A portion of the screens (global coordinates), at the largest scale involved
        Window    ///< A window, alone
    };

    enum class Dest
    {
        File,      ///< Saved
        Clipboard, ///< To the clipboard (PNG), never saved
        Open       ///< Saved, then opened (with openWith, or the default app)
    };

    struct Result
    {
        bool ok { false };
        std::vector<std::string> paths {}; ///< Saved files (none for the clipboard)
        std::string error {};
    };

    struct Request
    {
        Kind kind { Kind::Screens };

        std::vector<std::string> outputs {}; ///< Screens: these outputs (names), in order. Empty: all
        SkIRect rect {};                  ///< Rect: global coordinates
        CZWeak<LToplevelRole> window {};     ///< Window
        bool shadow { true };             ///< Window: with its shadow
        bool cursor { false };            ///< The mouse pointer included (not for windows)

        Dest dest { Dest::File };

        /// Explicit files, one per image (e.g. from cz-screencapture). Empty: from the settings
        /// (folder and name, see CaptureSettings). Extra images without a file are dropped.
        std::vector<std::filesystem::path> files {};
        std::string type {};                 ///< Image format. Empty: the files' extension, or the settings'
        std::string openWith {};             ///< Open: a desktop entry id. Empty: the default app
        bool thumbnail { false };         ///< The floating thumbnail (File and Open only)
        bool sound { true };              ///< The shutter sound

        /// Called once done (main thread).
        std::function<void(const Result &)> done {};
    };

    /// A request as the shortcuts and the toolbar make them: from the settings (destination, format,
    /// thumbnail, shadow, cursor, sound). @p clipboard: Control held (always to the clipboard).
    Request FromSettings(Kind kind, bool clipboard) noexcept;

    /// Takes it on the next frames. Main thread.
    void Take(Request request) noexcept;

    /// Whether a capture is in progress (its frames are pending).
    bool Busy() noexcept;

    /// Called by Output::paintGL() once the frame is rendered: reads what's requested.
    void Capture(Output &output) noexcept;

    /// Whether @p output's next frame is read (it must be painted, see Output::paintGL()).
    bool Pending(Output &output) noexcept;

    /* Helpers (also for ScreenRecorder) */

    /**
     * @brief Reads @p region (global coordinates, within the output) of @p output's current frame, as
     *        shown (rotated/flipped back), at its buffer's resolution. Its paint thread, after
     *        rendering.
     *
     * @param scale Set to the image's pixels per logical unit.
     */
    bool ReadFrame(Output &output, const SkIRect &region, SkBitmap &bitmap, SkScalar &scale) noexcept;

    /// The cursor's image, and where it's drawn (global coordinates). False if it's hidden.
    bool ReadCursor(SkBitmap &bitmap, SkRect &rect) noexcept;

    /// "<name> <date> at <time>" (see CaptureSettings), without extension.
    std::string BaseName(const std::string &defaultName) noexcept;

    /// "<dir>/<base>.<ext>", or "<dir>/<base> (n).<ext>" if taken.
    std::filesystem::path FreePath(const std::filesystem::path &dir, const std::string &base, const std::string &ext) noexcept;

    /// Opens @p path with @p desktopId (empty: the default app for it).
    void Open(const std::string &path, const std::string &desktopId = {}) noexcept;

    /// Single-quoted for a shell command.
    std::string ShellQuote(const std::string &str) noexcept;

    /// Encodes @p bitmap as @p type (see CaptureSettings::ValidType()). Empty on failure. Any thread.
    std::string Encode(const SkBitmap &bitmap, const std::string &type) noexcept;

    /// Writes @p data to @p path, atomically (a hidden temporary file renamed). Any thread.
    bool WriteFile(const std::filesystem::path &path, const std::string &data) noexcept;
}

#endif // SCREENSHOT_H
