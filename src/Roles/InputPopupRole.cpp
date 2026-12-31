#include <Roles/InputPopupRole.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LOutput.h>
#include <Louvre/Seat/LSeat.h>
#include <Seat/TextInput.h>

SkIRect InputPopupRole::bounds() const
{
    const SkIRect screen { LInputPopupRole::bounds() };

    for (LOutput *output : compositor()->outputs())
    {
        if (output->rect() != screen)
            continue;

        SkIRect available { output->availableGeometry() }; // Output-local
        available.offset(output->pos().x(), output->pos().y());
        return available.isEmpty() ? screen : available;
    }

    return screen;
}

SkIPoint InputPopupRole::rolePos() const
{
    LSurface *field { seat()->textInput()->surface() };

    if (field && m_emojiPos && surface()->mapped())
        return field->rolePos() + *m_emojiPos;

    const SkIPoint pos { LInputPopupRole::rolePos() };

    if (field && TextInput::IsEmojiPicker(client()))
        m_emojiPos = pos - field->rolePos();

    return pos;
}
