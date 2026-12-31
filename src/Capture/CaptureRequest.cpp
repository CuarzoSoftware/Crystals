#include <Capture/CaptureRequest.h>
#include <Capture/MainQueue.h>
#include <Core/CaptureManager.h>
#include <Core/Crystals.h>
#include <Core/SessionLock.h>
#include <Scene/Scene.h>
#include <Seat/Pointer.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Manager/LImageCaptureSession.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Seat/LOutput.h>
#include <Louvre/Seat/LDND.h>
#include <Louvre/Seat/LSeat.h>
#include <CZ/AK/AKTheme.h>
#include <CZ/AK/Effects/AKBackgroundBoxShadowEffect.h>
#include <CZ/AK/Nodes/AKButton.h>
#include <CZ/AK/Nodes/AKContainer.h>
#include <CZ/AK/Nodes/AKRoundSolidColor.h>
#include <CZ/AK/Nodes/AKSolidColor.h>
#include <CZ/AK/Nodes/AKText.h>
#include <CZ/Core/CZTime.h>
#include <CZ/Core/CZWeak.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <memory>
#include <unordered_set>

namespace
{
    struct Dialog final : public AKSolidColor
    {
        Dialog() noexcept;

        void ask(LImageCaptureSession &s, LOutput &output) noexcept;
        void place(LOutput &output) noexcept;
        void updateButtons() noexcept;
        AKButton *buttonAt(SkPoint pos) noexcept;

        CZWeak<LImageCaptureSession> session;
        CZWeak<LToplevelRole> sourceWindow; // What it captures: the session stops once it goes away
        CZWeak<LOutput> sourceOutput;
        UInt32 shownMs { 0 };
        AKButton *pressed { nullptr };

        AKContainer screen { YGFlexDirectionColumn, false, this };
        AKRoundSolidColor card { AKTheme::WindowBackground, 12, &screen };
        AKBackgroundBoxShadowEffect shadow { 32.f, { 0, 12 }, 0x60000000, false, &card };
        AKText title { "", &card };
        AKText text { "Only allow it if you have just asked it to share, record or capture something.", &card };
        AKContainer buttons { YGFlexDirectionRow, false, &card };
        AKButton deny { "Don’t Allow", &buttons };
        AKButton allow { "Allow", &buttons };
    };

    std::unique_ptr<Dialog> s_dialog;

    // Pressed while it's shown: their releases are taken too, even once it's hidden
    std::unordered_set<UInt32> s_keys, s_buttons;

    bool Shown() noexcept
    {
        return s_dialog && s_dialog->visible();
    }

    // Not on any screen yet, or not anymore: Kay can't tell which ones to repaint
    void RepaintAll() noexcept
    {
        for (LOutput *output : compositor()->outputs())
            output->repaint();
    }

    // The pointer is given to what's under it now, without waiting for a movement
    void UpdatePointer() noexcept
    {
        MainQueue::Post([]{
            if (!seat() || !seat()->pointer())
                return;

            if (CaptureRequest::TakesPointer())
            {
                const CZPointerMoveEvent e;
                seat()->pointer()->pointerMoveEvent(e);
            }
            else if (!Shown())
                static_cast<Pointer*>(seat()->pointer())->scheduleRefresh();
        });
    }

    Dialog::Dialog() noexcept : AKSolidColor(0x40000000)
    {
        // Over all the screens. Clicks are taken from the pointer (see PointerButton()), not by the nodes
        setPassive();
        setVisible(false);
        layout().setPositionType(YGPositionTypeAbsolute);

        screen.setPassive();
        screen.layout().setPositionType(YGPositionTypeAbsolute);
        screen.layout().setJustifyContent(YGJustifyCenter);
        screen.layout().setAlignItems(YGAlignCenter);

        card.setPassive();
        card.layout().setWidth(320.f);
        card.layout().setPadding(YGEdgeAll, 20.f);
        card.layout().setGap(YGGutterAll, 10.f);

        title.setFontSize(15.f);
        title.setFontStyle(SkFontStyle::Bold());
        title.setMaxLines(4); // Apps choose the titles of their windows
        text.setFontSize(12.f);
        text.setTextColor(AKTheme::SecondaryLabel);

        for (AKText *t : { &title, &text })
        {
            t->setPassive();
            t->setWraps(true);
        }

        buttons.setPassive();
        buttons.layout().setMargin(YGEdgeTop, 6.f);
        buttons.layout().setGap(YGGutterAll, 8.f);
        deny.setStyle(AKButton::Style::Secondary);
        allow.setStyle(AKButton::Style::Accent);

        for (AKButton *button : { &deny, &allow })
        {
            button->setPassive();
            button->layout().setFlexGrow(1.f);
            button->layout().setFlexBasis(0.f);
            button->layout().setHeight(28.f);
        }

        // Not from here: the session may not know yet
        sourceWindow.setOnDestroyCallback([](LToplevelRole*) { MainQueue::Post([]{ CaptureRequest::Sync(); }); });
        sourceOutput.setOnDestroyCallback([](LOutput*) { MainQueue::Post([]{ CaptureRequest::Sync(); }); });
    }

    void Dialog::ask(LImageCaptureSession &s, LOutput &output) noexcept
    {
        session.reset(&s);
        shownMs = CZTime::Ms();
        pressed = nullptr;

        const std::string program { CaptureManager::ProgramName(s.client()) };
        const std::string app { program.empty() ? "An app" : "“" + program + "”" };

        if (LToplevelRole *window { s.toplevel() })
            title.setText(app + " wants to see the window “" + window->title() + "”");
        else
            title.setText(app + " wants to see your screen");

        sourceWindow.reset(s.toplevel());
        sourceOutput.reset(s.output());
        place(output);

        setParent(nullptr);
        setParent(&GetScene()->captureContent);
        setVisible(true);
        updateButtons();
        RepaintAll();
        UpdatePointer();
    }

    void Dialog::place(LOutput &output) noexcept
    {
        SkIRect all { SkIRect::MakeEmpty() };

        for (LOutput *o : compositor()->outputs())
            all.join(o->rect());

        layout().setPosition(YGEdgeLeft, all.x());
        layout().setPosition(YGEdgeTop, all.y());
        layout().setWidth(all.width());
        layout().setHeight(all.height());

        const SkIRect rect { output.rect() };
        screen.layout().setPosition(YGEdgeLeft, rect.x() - all.x());
        screen.layout().setPosition(YGEdgeTop, rect.y() - all.y());
        screen.layout().setWidth(rect.width());
        screen.layout().setHeight(rect.height());
    }

    AKButton *Dialog::buttonAt(SkPoint pos) noexcept
    {
        for (AKButton *button : { &deny, &allow })
            if (button->worldRect().contains(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y())))
                return button;

        return nullptr;
    }

    void Dialog::updateButtons() noexcept
    {
        AKButton *over { CaptureRequest::TakesPointer() ? buttonAt(CZ::cursor()->pos()) : nullptr };

        for (AKButton *button : { &deny, &allow })
        {
            button->setHovered(button == over && (!pressed || pressed == button));
            button->setPressed(button == over && pressed == button);
        }
    }

    void Answer(bool allow) noexcept
    {
        if (LImageCaptureSession *session { s_dialog->session.get() })
            CaptureManager::Answer(*session, allow);

        CaptureRequest::Sync();
    }
}

void CaptureRequest::Sync() noexcept
{
    // Still waiting for the answer
    if (Shown() && s_dialog->session && s_dialog->session->state() == LImageCaptureSession::Pending)
        return;

    LImageCaptureSession *next { CaptureManager::FirstPending() };

    // Asked once there's a screen (see OutputsChanged())
    LOutput *output { cursor() ? cursor()->output() : nullptr };

    if (next && output && GetScene())
    {
        if (!s_dialog)
            s_dialog = std::make_unique<Dialog>();

        s_dialog->ask(*next, *output);
        return;
    }

    if (!Shown())
        return;

    s_dialog->session.reset();
    s_dialog->sourceWindow.reset();
    s_dialog->sourceOutput.reset();
    s_dialog->pressed = nullptr;
    s_dialog->setVisible(false);
    RepaintAll();
    UpdatePointer();
}

void CaptureRequest::Forget(const LImageCaptureSession *session) noexcept
{
    if (!Shown() || (s_dialog->session && s_dialog->session.get() != session))
        return;

    s_dialog->session.reset();

    // Not now: it's being destroyed, and the others of its app may be about to be
    MainQueue::Post([]{ Sync(); });
}

void CaptureRequest::OutputsChanged() noexcept
{
    MainQueue::Post([]{
        Sync();

        if (Shown() && cursor()->output())
        {
            s_dialog->place(*cursor()->output());
            RepaintAll();
        }
    });
}

void CaptureRequest::Raise() noexcept
{
    if (!Shown())
        return;

    s_dialog->setParent(nullptr);
    s_dialog->setParent(&GetScene()->captureContent);
}

bool CaptureRequest::Active() noexcept
{
    return Shown() && !SessionLockManager::IsLocked();
}

bool CaptureRequest::TakesPointer() noexcept
{
    if (!Active())
        return false;

    for (UInt32 button : seat()->pointer()->pressedButtons)
        if (!s_buttons.contains(button))
            return false;

    return !seat()->dnd()->dragging();
}

bool CaptureRequest::KeyEvent(const CZKeyboardKeyEvent &e) noexcept
{
    if (!e.isPressed)
        return s_keys.erase(e.code) > 0;

    if (!Active())
        return s_keys.contains(e.code); // Repeats of the one that closed it

    // Repeats of a key pressed before are the client's
    if (e.isRepeat && !s_keys.contains(e.code))
        return false;

    s_keys.insert(e.code);

    if (e.code == KEY_ESC && !e.isRepeat)
        Answer(false);

    return true;
}

bool CaptureRequest::PointerMove() noexcept
{
    if (!TakesPointer())
        return false;

    s_dialog->updateButtons();
    return true;
}

bool CaptureRequest::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    if (!e.pressed && s_buttons.erase(e.button) == 0)
        return false;

    if (!Active())
        return !e.pressed;

    if (e.pressed)
    {
        // Another one, pressed before, is held: the client's until it's released
        for (UInt32 button : seat()->pointer()->pressedButtons)
            if (button != e.button && !s_buttons.contains(button))
                return false;

        s_buttons.insert(e.button);
    }

    if (e.button != BTN_LEFT)
        return true;

    AKButton *over { s_dialog->buttonAt(cursor()->pos()) };

    if (e.pressed)
    {
        // A click that was meant for what was there before
        if (CZTime::Ms() - s_dialog->shownMs >= ClickDelayMs)
            s_dialog->pressed = over;

        s_dialog->updateButtons();
        return true;
    }

    AKButton *pressed { s_dialog->pressed };
    s_dialog->pressed = nullptr;
    s_dialog->updateButtons();

    if (pressed && pressed == over)
        Answer(pressed == &s_dialog->allow);

    return true;
}

void CaptureRequest::Clear() noexcept
{
    s_dialog.reset();
    s_keys.clear();
    s_buttons.clear();
}
