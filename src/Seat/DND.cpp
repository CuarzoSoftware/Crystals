#include <Seat/DND.h>
#include <Effects/DNDReturnAnimation.h>
#include <Louvre/Roles/LDNDIconRole.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Roles/LLayerRole.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Seat/LSeat.h>
#include <Seat/Pointer.h>
#include <Core/Events/CZPointerMoveEvent.h>
#include <Capture/MainQueue.h>

// Targets answer a moment after the drag enters them: meanwhile it's not shown as refused
static constexpr UInt32 RefusedDelayMs { 80 };

DND::DND(const void *params) noexcept : LDND(params),
    m_refusedTimer([this](CZTimer *){
        m_shape = CZCursorShape::NoDrop;
        updateCursor();
    })
{}

void DND::startDragRequest()
{
    LDND::startDragRequest();

    if (!dragging())
        return;

    m_startCursor = cursor()->pos();
    m_iconImage.reset();

    // Shelf keeps a dragged app in the slot it was moved to, and flies it there by itself.
    LSurface *from { origin() };

    if (from && from->parent())
        from = from->topmostParent();

    m_returnsByItself = from && from->layerRole() && from->layerRole()->scope() == "cz-shelf-dock";

    // Until it's known what's under it
    m_shape = CZCursorShape::Default;
    updateCursor();
    feedbackChanged();

    // Offered to what's under the cursor without waiting for it to move
    if (setsCursor())
        MainQueue::Post([]{
            if (auto *pointer { seat()->pointer() }; pointer && static_cast<DND*>(seat()->dnd())->setsCursor())
                pointer->pointerMoveEvent(CZPointerMoveEvent{});
        });
}

bool DND::setsCursor() const noexcept
{
    return dragging() && !triggeringEvent().isTouchEvent() && hasSource() && !m_returnsByItself;
}

void DND::updateCursor() noexcept
{
    if (setsCursor())
        Pointer::SetShape(m_shape);
}

void DND::feedbackChanged()
{
    if (!setsCursor())
        return;

    if (!accepted())
    {
        if (m_shape != CZCursorShape::NoDrop && !m_refusedTimer.running())
            m_refusedTimer.start(RefusedDelayMs);

        return;
    }

    m_refusedTimer.stop();

    switch (action())
    {
    case Copy:
        m_shape = CZCursorShape::Copy;
        break;
    case Ask:
        m_shape = CZCursorShape::DragAndDropAsk;
        break;
    default:
        m_shape = CZCursorShape::Move;
        break;
    }

    updateCursor();
}

void DND::dropped()
{
    m_refusedTimer.stop();

    // Snapshot the icon before it's unmapped: it's animated back if the drop isn't taken.
    m_iconImage.reset();
    m_dropCursor = cursor()->pos();

    if (icon() && icon()->surface() && icon()->surface()->mapped())
    {
        LSurface *surface { icon()->surface() };
        m_iconImage = surface->image();
        m_iconRect = SkRect::Make(SkIRect::MakePtSize(surface->rolePos(), surface->size()));

        // The dock flies the app into its slot by itself, starting from here: keep the icon a moment
        // so there's no frame without it while its own copy shows up (Shelf's DOCK_DROP_FLY_HOLD_MS).
        if (m_returnsByItself)
            DNDReturnAnimation::Hold(m_iconImage, m_iconRect, 80);

        // A rejected drop uses it right away (cancelled() runs within drop()): an accepted one
        // shouldn't keep the client's buffer referenced.
        CZTimer::OneShot(0, [this](CZTimer *){ m_iconImage.reset(); });
    }

    LDND::dropped();
}

void DND::cancelled()
{
    m_refusedTimer.stop();

    // Without a drop (e.g. the client cancelled) the cursor is still the drag's
    if (setsCursor())
        Pointer::SetShape(CZCursorShape::Default);

    if (auto *pointer { static_cast<Pointer*>(seat()->pointer()) })
        pointer->scheduleRefresh();

    // Cancelled without a drop (e.g. Escape, or the client cancelled): the icon is still there.
    if (!m_iconImage && icon() && icon()->surface() && icon()->surface()->mapped())
    {
        LSurface *surface { icon()->surface() };
        m_iconImage = surface->image();
        m_iconRect = SkRect::Make(SkIRect::MakePtSize(surface->rolePos(), surface->size()));
        m_dropCursor = cursor()->pos();
    }

    // Back to where the icon started (it followed the cursor, keeping its offset to it).
    if (m_iconImage && !m_returnsByItself)
        DNDReturnAnimation::Start(m_iconImage, m_iconRect,
            SkPoint::Make(m_iconRect.x() + m_startCursor.x() - m_dropCursor.x(),
                          m_iconRect.y() + m_startCursor.y() - m_dropCursor.y()));

    m_iconImage.reset();
    LDND::cancelled();
}
