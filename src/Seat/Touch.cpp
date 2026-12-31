#include <Seat/Touch.h>
#include <Seat/Pointer.h>
#include <Seat/Output.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LDND.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Seat/LTouchPoint.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <Core/Events/CZTouchCancelEvent.h>
#include <Core/Events/CZTouchFrameEvent.h>
#include <Core/Events/CZTouchMoveEvent.h>
#include <Core/Events/CZTouchUpEvent.h>
#include <Core/CZCore.h>
#include <Core/SessionLock.h>
#include <Core/Workspaces.h>
#include <Capture/CaptureUI.h>
#include <Capture/CaptureRequest.h>
#include <Effects/Expose.h>
#include <linux/input-event-codes.h>
#include <algorithm>

static constexpr UInt32 PressDelayMs { 90 };        // For more fingers to land before pressing
static constexpr SkScalar Slop { 10.f };            // How much a finger moves without meaning to
static constexpr size_t SwipeFingers { 3 };
static constexpr SkScalar SwipeDecideDistance { 20.f };

// How much of the screen (its width and height) the fingers go through for a whole swipe
static constexpr SkScalar SwipeWidth { 0.6f };
static constexpr SkScalar SwipeHeight { 0.35f };

Touch::Touch(const void *params) noexcept : LTouch(params)
{
    m_pressTimer.setCallback([this](CZTimer *) { press(); });
}

Touch::Finger *Touch::find(Int32 id) noexcept
{
    const auto it { std::find_if(m_fingers.begin(), m_fingers.end(), [id](const Finger &f) { return f.id == id; }) };
    return it == m_fingers.end() ? nullptr : &*it;
}

SkPoint Touch::center() const noexcept
{
    SkPoint sum { 0.f, 0.f };

    for (const Finger &finger : m_fingers)
        sum += finger.pos;

    return sum * (1.f / SkScalar(std::max<size_t>(1, m_fingers.size())));
}

bool Touch::canSwipe() const noexcept
{
    if (m_fingers.size() != SwipeFingers || SessionLockManager::IsLocked() || CaptureUI::Active() || CaptureRequest::Active())
        return false;

    // Something is being dragged with one of them
    if (m_pointing && m_pointing->pressed)
        return false;

    if (seat()->dnd()->dragging() && seat()->dnd()->triggeringEvent().isTouchEvent())
        return false;

    // All of them moved the same way (not a pinch)
    SkPoint sum { 0.f, 0.f };

    for (const Finger &finger : m_fingers)
        sum += finger.pos - finger.start;

    return sum.length() >= SwipeDecideDistance * SwipeFingers &&
        std::all_of(m_fingers.begin(), m_fingers.end(), [&sum](const Finger &f) { return SkPoint::DotProduct(f.pos - f.start, sum) > 0.f; });
}

/* ----------------------------------------- Events ----------------------------------------- */

void Touch::touchDownEvent(const CZTouchDownEvent &e)
{
    LOutput *output { outputFor(e.device.get()) };

    if (!output)
        return;

    const SkPoint pos { toGlobal(output, e.pos) };
    const bool first { m_fingers.empty() };

    std::erase_if(m_fingers, [&e](const Finger &f) { return f.id == e.id; });
    m_fingers.push_back({ e.id, pos, pos });

    for (Finger &finger : m_fingers)
        finger.start = finger.pos;

    if (first)
        m_state = !SessionLockManager::IsLocked() && Pointer::HandledAt(pos) ? State::Pointer : State::Clients;

    switch (m_state)
    {
    case State::Pointer:
        if (first)
        {
            m_pointing = { e, pos };
            m_pressTimer.start(PressDelayMs);
        }
        // Not a click: maybe a swipe
        else if (m_pointing && !m_pointing->pressed)
        {
            m_pressTimer.stop();
            m_pointing.reset();
        }
        break;
    case State::Clients:
    {
        LTouch::touchDownEvent(e);

        // Activates what was touched
        if (const LTouchPoint *point { findTouchPoint(e.id) }; point && !SessionLockManager::IsLocked())
            static_cast<Pointer*>(seat()->pointer())->surfaceClicked(point->surface(), BTN_LEFT, true);
        break;
    }
    case State::Swipe:
        m_swipeCenter = center();
        break;
    default:
        break;
    }
}

void Touch::touchMoveEvent(const CZTouchMoveEvent &e)
{
    Finger *finger { find(e.id) };
    LOutput *output { outputFor(e.device.get()) };

    if (!finger || !output)
        return;

    finger->pos = toGlobal(output, e.pos);

    if (m_state == State::Clients)
        LTouch::touchMoveEvent(e);
    else if (m_state == State::Pointer && m_pointing && m_pointing->down.id == e.id)
    {
        if (!m_pointing->pressed && SkPoint::Distance(finger->pos, m_pointing->start) > Slop)
            press();

        if (m_pointing && m_pointing->pressed)
            movePointer(finger->pos, e);
    }
}

void Touch::touchUpEvent(const CZTouchUpEvent &e)
{
    if (!find(e.id))
        return;

    std::erase_if(m_fingers, [&e](const Finger &f) { return f.id == e.id; });

    if (m_state == State::Clients)
        LTouch::touchUpEvent(e);
    else if (m_state == State::Swipe)
    {
        m_state = State::Ignored;
        m_swipe.end(false);
    }
    else if (m_pointing && m_pointing->down.id == e.id)
    {
        press();

        if (m_pointing)
            button(false, e);

        m_pointing.reset();
    }

    lifted();
}

void Touch::touchFrameEvent(const CZTouchFrameEvent &e)
{
    updateSwipe(e);
    LTouch::touchFrameEvent(e);
}

void Touch::touchCancelEvent(const CZTouchCancelEvent &e)
{
    m_fingers.clear();
    m_pressTimer.stop();

    if (m_state == State::Swipe)
        m_swipe.end(true);

    if (m_pointing && m_pointing->pressed)
        button(false, e);

    m_pointing.reset();
    LTouch::touchCancelEvent(e);
    lifted();
}

void Touch::lifted() noexcept
{
    if (!m_fingers.empty())
        return;

    m_state = State::Clients;
    static_cast<Pointer*>(seat()->pointer())->scheduleRefresh();
}

/* ----------------------------------------- Swipes ----------------------------------------- */

void Touch::updateSwipe(const CZTouchFrameEvent &e) noexcept
{
    if (m_state == State::Swipe)
    {
        const SkPoint now { center() };
        SkPoint delta { now - m_swipeCenter };
        m_swipeCenter = now;
        delta.set(delta.x() * m_swipeScale.x(), delta.y() * m_swipeScale.y());

        if (!delta.isZero())
            m_swipe.update(delta);

        return;
    }

    if (m_state == State::Ignored || !canSwipe())
        return;

    // The clients forget the fingers
    m_state = State::Swipe;
    CZTouchCancelEvent cancel {};
    cancel.device = e.device;
    cancel.ms = e.ms;
    cancel.us = e.us;
    LTouch::touchCancelEvent(cancel);

    // They happen in the output where the cursor is
    LOutput *output { outputFor(e.device.get()) };
    const SkPoint now { center() };

    if (output && cursor()->output() != output)
        cursor()->setPos(now);

    const SkISize size { output ? output->size() : SkISize::Make(1920, 1080) };
    m_swipeScale.set(Workspaces::SwipeDistance / (SwipeWidth * size.width()), Expose::SwipeDistance / (SwipeHeight * size.height()));
    m_swipeCenter = now;

    SkPoint delta { 0.f, 0.f };

    for (const Finger &finger : m_fingers)
        delta += (finger.pos - finger.start) * (1.f / SwipeFingers);

    m_swipe.begin(delta, {});
}

/* ----------------------------------------- Pointer ----------------------------------------- */

void Touch::press() noexcept
{
    m_pressTimer.stop();

    if (!m_pointing || m_pointing->pressed)
        return;

    m_pointing->pressed = true;
    movePointer(m_pointing->start, m_pointing->down);

    if (m_pointing)
        button(true, m_pointing->down);
}

template <class T>
static T MakeFrom(const CZInputEvent &from, Int32 id) noexcept
{
    T e {};
    e.device = from.device;
    e.ms = from.ms;
    e.us = from.us;
    e.touchId = id;
    return e;
}

void Touch::movePointer(const SkPoint &pos, const CZInputEvent &from) noexcept
{
    auto e { MakeFrom<CZPointerMoveEvent>(from, m_pointing->down.id) };
    e.delta = e.deltaUnaccelerated = pos - cursor()->pos();
    CZCore::Get()->sendEvent(e, *seat()->pointer());
}

void Touch::button(bool pressed, const CZInputEvent &from) noexcept
{
    auto e { MakeFrom<CZPointerButtonEvent>(from, m_pointing->down.id) };
    e.serial = from.serial;
    e.button = BTN_LEFT;
    e.pressed = pressed;
    CZCore::Get()->sendEvent(e, *seat()->pointer());
}
