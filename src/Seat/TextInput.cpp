#include <Seat/TextInput.h>
#include <Louvre/LClient.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LSeat.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <fstream>
#include <string>

// By the name of its process: a client that may be an input method can already type anything (see Crystals::globalsFilter())
bool TextInput::IsEmojiPicker(LClient *client) noexcept
{
    pid_t pid { 0 };
    client->credentials(&pid);
    std::ifstream file { "/proc/" + std::to_string(pid) + "/comm" };
    std::string name;
    std::getline(file, name);
    return name == "cz-text-input";
}

LTextInput::InputMethodUse TextInput::inputMethodRequest(LClient *client)
{
    if (IsEmojiPicker(client))
        return Wait;

    // The user's: a single one
    for (LClient *other : inputMethods())
        if (!IsEmojiPicker(other))
            return Reject;

    return Use;
}

LClient *TextInput::emojiPicker() const noexcept
{
    for (LClient *client : inputMethods())
        if (IsEmojiPicker(client))
            return client;

    return nullptr;
}

bool TextInput::KeyEvent(const CZKeyboardKeyEvent &e) noexcept
{
    static bool taken { false };

    if (e.code != KEY_SPACE)
        return false;

    if (!e.isPressed)
    {
        const bool release { taken };
        taken = false;
        return release;
    }

    if (e.isRepeat && taken)
        return true;

    auto *keyboard { seat()->keyboard() };
    const auto held = [keyboard](UInt32 left, UInt32 right){ return keyboard->isKeyCodePressed(left) || keyboard->isKeyCodePressed(right); };

    if (!held(KEY_LEFTCTRL, KEY_RIGHTCTRL) || !held(KEY_LEFTMETA, KEY_RIGHTMETA) ||
        held(KEY_LEFTALT, KEY_RIGHTALT) || held(KEY_LEFTSHIFT, KEY_RIGHTSHIFT))
        return false;

    auto *textInput { static_cast<TextInput*>(seat()->textInput()) };

    if (!textInput || !textInput->active() || textInput->state().purpose == Password || textInput->state().purpose == Pin)
        return false;

    LClient *picker { textInput->emojiPicker() };

    if (!picker)
        return false;

    // The same shortcut hides it
    textInput->setInputMethod(textInput->inputMethod() == picker ? nullptr : picker);
    taken = true;
    return true;
}

void TextInput::Clicked(LSurface *surface) noexcept
{
    auto *textInput { static_cast<TextInput*>(seat()->textInput()) };

    if (!textInput || (surface && surface->isInPopup() && surface->client() == textInput->inputMethod()))
        return;

    if (LClient *picker { textInput->emojiPicker() }; picker && textInput->inputMethod() == picker)
        textInput->setInputMethod(nullptr);
}
