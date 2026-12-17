#ifndef DND_H
#define DND_H

#include <Louvre/Seat/LDND.h>
#include <Core/Types.h>
#include <Core/CZCursorShape.h>
#include <Core/CZTimer.h>
#include <Ream/RImage.h>
#include <CZ/skia/core/SkRect.h>
#include <memory>

/**
 * @brief Drag & drop sessions: the cursor tells what dropping would do, and icons of drops nobody takes
 *        slide back to where they came from.
 */
class DND final : public LDND
{
public:
    DND(const void *params) noexcept;

    void startDragRequest() override;
    void dropped() override;
    void cancelled() override;
    void feedbackChanged() override;

    /**
     * @brief The cursor shows what dropping here would do (copy, move, nothing...), whatever cursor the
     *        clients ask for.
     *
     * Not in touch drags, nor in the ones only the client that started them knows about: those internal to
     * it, and the dock's apps (they always go back to a slot).
     */
    bool setsCursor() const noexcept;

    /// Sets the cursor again, if something else changed it (see setsCursor()).
    void updateCursor() noexcept;

private:
    // Captured at the start: the return animation's destination is the icon's start position.
    SkPoint m_startCursor {};

    // Drags from the dock (Shelf) animate their own icon back into place.
    bool m_returnsByItself { false };

    // The icon's last frame, captured on drop() (the client unmaps it right after).
    std::shared_ptr<RImage> m_iconImage;
    SkRect m_iconRect {};
    SkPoint m_dropCursor {};

    // The current one, and the pending change to "no drop" (see feedbackChanged())
    CZCursorShape m_shape { CZCursorShape::Default };
    CZTimer m_refusedTimer;
};

#endif // DND_H
