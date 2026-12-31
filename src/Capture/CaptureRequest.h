#ifndef CAPTUREREQUEST_H
#define CAPTUREREQUEST_H

#include <Core/Types.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <CZ/skia/core/SkPoint.h>

namespace CZ { class LImageCaptureSession; }

/**
 * @brief Asks the user whether an app can capture a screen or a window (see CaptureManager).
 *
 * A dialog on the screen with the cursor, over everything else, about the first capture without an
 * answer. The others wait: each app is asked about on its own, but all the captures of an app that the
 * answer covers get it (see CaptureManager::Answer()).
 *
 * While it's shown it takes the pointer and the keyboard. Escape answers no, and no key
 * allows the capture: something may be being typed when it appears. For the same reason clicks do nothing until
 * it has been shown for ClickDelayMs. Buttons and keys pressed before are released where they were
 * pressed.
 *
 * Its nodes live in the scene's capture container: not in screenshots, and hidden while the session is
 * locked (it's back once unlocked).
 */
class CaptureRequest
{
public:
    static constexpr UInt32 ClickDelayMs { 500 };

    /// Shows the first capture without an answer, or hides it if there are none.
    static void Sync() noexcept;

    /// @p session went away, or stopped: it isn't asked about anymore.
    static void Forget(const LImageCaptureSession *session) noexcept;

    /// A screen was plugged, unplugged, moved or resized.
    static void OutputsChanged() noexcept;

    /// Above what was shown later in its container.
    static void Raise() noexcept;

    /// Shown, and the session isn't locked.
    static bool Active() noexcept;

    /* Whether it takes the event */
    static bool KeyEvent(const CZKeyboardKeyEvent &e) noexcept;
    static bool PointerMove() noexcept;  ///< The cursor is already in its new position
    static bool TakesPointer() noexcept; ///< Not while a button pressed before is held
    static bool PointerButton(const CZPointerButtonEvent &e) noexcept;

    static void Clear() noexcept;
};

#endif // CAPTUREREQUEST_H
