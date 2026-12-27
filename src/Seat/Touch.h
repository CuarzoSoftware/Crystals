#ifndef TOUCH_H
#define TOUCH_H

#include <Louvre/Seat/LTouch.h>
#include <Core/CZTimer.h>
#include <Core/CZWeak.h>
#include <Core/Events/CZPointerMoveEvent.h>
#include <Core/Events/CZTouchDownEvent.h>
#include <Seat/SystemSwipe.h>
#include <Core/Types.h>
#include <optional>
#include <vector>

/**
 * @brief Touch screens.
 *
 * - Clients get the fingers that land on their surfaces (Louvre's default).
 * - Over what Crystals handles by itself (Exposé, the decorations, the screenshot interface..., see
 *   Pointer::HandledAt()) a single finger is the pointer, with its left button pressed. It isn't pressed right
 *   away: more fingers may land, for a swipe.
 * - Swiping with three fingers, wherever they are: see SystemSwipe. Not until they move together: only then the
 *   clients are told to forget them.
 */
class Touch final : public LTouch
{
public:
    Touch(const void *params) noexcept;

    void touchDownEvent(const CZTouchDownEvent &e) override;
    void touchMoveEvent(const CZTouchMoveEvent &e) override;
    void touchUpEvent(const CZTouchUpEvent &e) override;
    void touchFrameEvent(const CZTouchFrameEvent &e) override;
    void touchCancelEvent(const CZTouchCancelEvent &e) override;

private:
    struct Finger
    {
        Int32 id;
        SkPoint pos;   // In compositor coordinates
        SkPoint start; // Where it was when the last one landed
    };

    // The finger that is the pointer
    struct Pointing
    {
        CZTouchDownEvent down;
        SkPoint start;
        bool pressed { false };
    };

    // What the fingers in the screen are doing
    enum class State { Clients, Pointer, Swipe, Ignored };

    Finger *find(Int32 id) noexcept;
    SkPoint center() const noexcept; // Of the fingers
    bool canSwipe() const noexcept;
    void updateSwipe(const CZTouchFrameEvent &e) noexcept;
    void press() noexcept;
    void movePointer(const SkPoint &pos, const CZInputEvent &from) noexcept;
    void button(bool pressed, const CZInputEvent &from) noexcept;
    void lifted() noexcept;

    State m_state { State::Clients };
    std::vector<Finger> m_fingers;
    std::optional<Pointing> m_pointing;
    CZTimer m_pressTimer;
    SystemSwipe m_swipe;
    SkPoint m_swipeCenter {};
    SkPoint m_swipeScale { 1.f, 1.f }; // To touchpad units
};

#endif // TOUCH_H
