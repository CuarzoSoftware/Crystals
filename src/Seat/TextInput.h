#ifndef TEXTINPUT_H
#define TEXTINPUT_H

#include <Louvre/Seat/LTextInput.h>
#include <Core/Types.h>

/**
 * @brief The text field being edited, its input method (e.g. IBus, see System Settings › Keyboard) and the emoji picker.
 *
 * The picker is cz-text-input: another input method, that waits next to the user's until it's asked for with
 * Ctrl+Super+Space (⌃⌘Space on macOS). It loses the turn with a click outside of it, or gives it back.
 */
class TextInput final : public LTextInput
{
public:
    TextInput(const void *params) noexcept : LTextInput(params) {}

    InputMethodUse inputMethodRequest(LClient *client) override;

    /// Ctrl+Super+Space, if there's a field to insert an emoji in. Otherwise it's for the app.
    static bool KeyEvent(const CZKeyboardKeyEvent &e) noexcept;

    /// Whether it's cz-text-input.
    static bool IsEmojiPicker(LClient *client) noexcept;

    /// Pressing anything else (nullptr: not a surface, e.g. a title bar) hides the emojis.
    static void Clicked(LSurface *surface) noexcept;

private:
    LClient *emojiPicker() const noexcept; // nullptr if it isn't running
};

#endif // TEXTINPUT_H
