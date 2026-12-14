#ifndef CAPTURESETTINGS_H
#define CAPTURESETTINGS_H

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

/**
 * @brief Screenshot and screen recording settings, like macOS's `com.apple.screencapture` defaults.
 *
 * Stored in `$XDG_CONFIG_HOME/cz-crystals/screenshot.conf` (`~/.config/cz-crystals/screenshot.conf`
 * by default), one `key=value` per line. Read again each time (Load()): it's tiny, and changes apply
 * right away. Written by the screenshot toolbar's Options menu (⇧⌘5, see CaptureUI) and by
 * `cz-screencapture defaults write <key> <value>` (the CLI shares this file's code: no compositor
 * dependencies here).
 *
 * Keys (the same names as macOS's, where there's one):
 * - `location`: the folder screenshots and recordings are saved to (`~` allowed). The desktop
 *   folder by default (XDG_DESKTOP_DIR, ~/Desktop if unset).
 * - `target`: `file` (the default), `clipboard` (screenshots only, recordings are always saved), or
 *   `preview` (saved, then opened with the default app for it).
 * - `type`: the image format: `png` (the default), `jpg`, `webp`, `tiff`, `bmp`, `gif`.
 * - `name`: the files' name, `Screenshot` by default (recordings: `Screen Recording`).
 * - `include-date`: `true` (the default) adds " <date> at <time>" to the name.
 * - `disable-shadow`: `true` captures windows without their shadow (false by default).
 * - `show-thumbnail`: `true` (the default) shows the floating thumbnail after a capture: the file is
 *   saved once it goes away.
 * - `show-cursor`: `true` includes the mouse pointer in screenshots (false by default). Recordings
 *   always show it.
 * - `show-clicks`: `true` shows mouse clicks in recordings (false by default).
 * - `disable-sound`: `true` doesn't play the shutter sound (false by default).
 * - `timer`: seconds to wait before capturing from the toolbar: `0` (the default), `5` or `10`.
 * - `audio`: `true` records the default microphone with screen recordings (false by default).
 * - `frame-rate`: screen recordings' maximum frames per second: `30` (the default), `60`, or
 *   `screen` (the screen's refresh rate: no limit but how fast it's repainted and encoded).
 * - `remember-selection`: `true` (the default): the toolbar starts with the last portion selected.
 * - `last-selection`: that portion, `x,y,w,h` (global coordinates).
 * - `style`: the toolbar's last mode: `screen`, `window`, `selection` (the default),
 *   `record-screen`, `record-selection`.
 */
struct CaptureSettings
{
    enum class Target { File, Clipboard, Preview };

    std::string location;              ///< As stored (empty: the default, see LocationDir())
    Target target { Target::File };
    std::string type { "png" };
    std::string name;                  ///< Empty: the default
    bool includeDate { true };
    bool disableShadow { false };
    bool showThumbnail { true };
    bool showCursor { false };
    bool showClicks { false };
    bool disableSound { false };
    int timer { 0 };
    bool audio { false };
    int frameRate { 30 };              ///< 0: the screen's refresh rate (no limit)
    bool rememberSelection { true };
    std::optional<std::array<int, 4>> lastSelection;
    std::string style { "selection" };

    static std::filesystem::path FilePath() noexcept;

    /// The current settings (defaults if never saved). Thread safe.
    static CaptureSettings Load() noexcept;

    /// Writes them (atomically). Returns false on failure.
    bool save() const noexcept;

    /// The folder to save to (location, or the desktop folder).
    std::filesystem::path locationDir() const noexcept;

    /// The desktop folder (XDG_DESKTOP_DIR, ~/Desktop if unset or $HOME), empty without HOME.
    static std::filesystem::path DesktopDir() noexcept;

    /// The documents folder (XDG_DOCUMENTS_DIR, ~/Documents if unset or $HOME), empty without HOME.
    static std::filesystem::path DocumentsDir() noexcept;

    /// Every key, as `key=value` lines (see the description).
    static const std::vector<std::string> &Keys() noexcept;

    /// The stored value of @p key (as written to the file), nothing if it's unknown.
    std::optional<std::string> get(const std::string &key) const noexcept;

    /// Sets @p key from its string form. False if the key or the value isn't valid.
    bool set(const std::string &key, const std::string &value) noexcept;

    /// Back to its default value. False if the key isn't valid.
    bool reset(const std::string &key) noexcept;

    /// Whether @p type is an image format that can be written (see the description).
    static bool ValidType(const std::string &type) noexcept;
};

#endif // CAPTURESETTINGS_H
