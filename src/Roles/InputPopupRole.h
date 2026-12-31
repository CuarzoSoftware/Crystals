#ifndef INPUTPOPUPROLE_H
#define INPUTPOPUPROLE_H

#include <Louvre/Roles/LInputPopupRole.h>
#include <Core/Types.h>
#include <optional>

/**
 * @brief Popups of the input method (e.g. IBus's candidates) and the emojis, next to the text cursor: not over the top bar nor the
 *        dock, as the other popups (see PopupRole).
 */
class InputPopupRole final : public LInputPopupRole
{
public:
    InputPopupRole(const void *params) noexcept : LInputPopupRole(params) {}
    SkIRect bounds() const override;

    /// The emojis stay where they were shown, relative to the window: each one inserted moves the text cursor, and the
    /// next one would no longer be under the pointer.
    SkIPoint rolePos() const override;

private:
    mutable std::optional<SkIPoint> m_emojiPos; // Relative to the surface with the text field
};

#endif // INPUTPOPUPROLE_H
