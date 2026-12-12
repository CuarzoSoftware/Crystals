#ifndef FLOATINGTHUMBNAIL_H
#define FLOATINGTHUMBNAIL_H

#include <Core/Types.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <CZ/skia/core/SkBitmap.h>
#include <filesystem>
#include <functional>
#include <string>

/**
 * @brief The floating thumbnail shown after a screenshot or a screen recording, like macOS's.
 *
 * It slides in at the bottom-right corner of the screen with the cursor and slides out after a few
 * seconds (not while the pointer is over it). The file is saved then (screenshots are kept in
 * memory meanwhile). Meanwhile:
 * - Clicking it saves it and opens it (with the default app for it).
 * - Swiping it (dragging it) to the right saves it right away.
 * - Right-clicking it shows a menu: Save to Desktop / Documents / Clipboard, Open, Show in Folder,
 *   Delete, Close.
 * - Another capture saves it right away (see Flush()).
 *
 * It lives in the scene's capture container (hidden while capturing, see Screenshot).
 */
namespace FloatingThumbnail
{
    struct Item
    {
        SkBitmap preview {};              ///< Small (see Screenshot)
        std::filesystem::path path {};    ///< Where it's saved
        std::string data {};              ///< Its content, to be written. Empty: already saved (recordings)
        bool open { false };           ///< Opened once saved (the Preview destination)
        std::string openWith {};          ///< A desktop entry id, empty: the default app
        bool video { false };          ///< A screen recording (its first frame as preview)

        /// Once it went away: whether it was saved (false: deleted, or copied to the clipboard).
        std::function<void(bool saved)> done {};
    };

    /// Shows it (the one shown is saved first). Main thread.
    void Show(Item item) noexcept;

    /// Saves the one shown right away, and hides it.
    void Flush() noexcept;

    bool Shown() noexcept;

    /// The pointer moved to @p pos (global): returns whether it takes it (over it, its menu, or dragging it).
    bool PointerMove(SkPoint pos) noexcept;

    /// Returns whether it takes the button event (see PointerMove()).
    bool PointerButton(const CZPointerButtonEvent &e, SkPoint pos) noexcept;

    /// Escape: closes its menu. Returns whether it took the key.
    bool Escape() noexcept;

    /// Saves the one shown, removes it (see Crystals' uninitialization).
    void Clear() noexcept;
}

#endif // FLOATINGTHUMBNAIL_H
