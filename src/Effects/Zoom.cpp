#include <Effects/Zoom.h>
#include <Core/AccessibilitySettings.h>
#include <Seat/Output.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LSeat.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>

using namespace CZ;

static bool ModifierHeld() noexcept
{
    const auto *kb { seat()->keyboard() };

    switch (AccessibilitySettings::ZoomModifier())
    {
    case AccessibilitySettings::Modifier::Alt:
        return kb->isKeyCodePressed(KEY_LEFTALT) || kb->isKeyCodePressed(KEY_RIGHTALT);
    case AccessibilitySettings::Modifier::Super:
        return kb->isKeyCodePressed(KEY_LEFTMETA) || kb->isKeyCodePressed(KEY_RIGHTMETA);
    default:
        return kb->isKeyCodePressed(KEY_LEFTCTRL) || kb->isKeyCodePressed(KEY_RIGHTCTRL);
    }
}

// The size of the part of @p rect shown magnified @p factor times
static SkISize ViewportSize(const SkIRect &rect, Float32 factor) noexcept
{
    return SkISize::Make(
        std::max(1, Int32(std::lround(Float32(rect.width()) / factor))),
        std::max(1, Int32(std::lround(Float32(rect.height()) / factor))));
}

bool Zoom::ScrollEvent(const CZPointerScrollEvent &e) noexcept
{
    if (!AccessibilitySettings::ScrollZoom() || !ModifierHeld())
        return false;

    auto *output { static_cast<Output*>(cursor()->output()) };

    if (!output)
        return false;

    // Taken even if it doesn't zoom (sideways, the end of a finger scroll): apps don't scroll meanwhile
    if (!e.hasY || e.axes.y() == 0.f)
        return true;

    const SkIRect rect { output->rect() };
    const Float32 prev { output->zoomFactor };
    Float32 factor { std::clamp(prev * std::exp(-e.axes.y() * FactorPerUnit), 1.f, MaxFactor) };

    // Back to normal rather than a hair above it
    if (factor < 1.01f)
        factor = 1.f;

    if (factor == prev)
        return true;

    // Around the cursor: what's under it stays there (the viewport's sizes are whole points, the
    // factors those sizes give are used)
    const SkPoint p { cursor()->pos() };
    const SkPoint origin { prev > 1.f ? output->zoomOrigin : SkPoint::Make(rect.x(), rect.y()) };
    const SkISize prevSize { prev > 1.f ? ViewportSize(rect, prev) : rect.size() };
    const SkISize size { ViewportSize(rect, factor) };

    output->zoomFactor = factor;
    output->zoomOrigin.set(
        p.x() - (p.x() - origin.x()) * Float32(size.width()) / Float32(prevSize.width()),
        p.y() - (p.y() - origin.y()) * Float32(size.height()) / Float32(prevSize.height()));
    output->repaint();
    return true;
}

Float32 Zoom::CursorFactor() noexcept
{
    const auto *output { static_cast<const Output*>(cursor()->output()) };
    return output ? output->zoomFactor : 1.f;
}

SkIRect Zoom::Viewport(Output &output) noexcept
{
    const SkIRect rect { output.rect() };

    if (output.zoomFactor <= 1.f || rect.isEmpty())
    {
        output.zoomFactor = 1.f;
        output.setZoomRect(SkRect::MakeEmpty());
        return rect;
    }

    const SkISize size { ViewportSize(rect, output.zoomFactor) };
    SkPoint &o { output.zoomOrigin };

    // The cursor reached an edge: the magnified part moves with it
    if (cursor()->output() == &output)
    {
        const SkPoint p { cursor()->pos() };

        if (p.x() < o.x())
            o.fX = p.x();
        else if (p.x() > o.x() + size.width() - 1.f)
            o.fX = p.x() - size.width() + 1.f;

        if (p.y() < o.y())
            o.fY = p.y();
        else if (p.y() > o.y() + size.height() - 1.f)
            o.fY = p.y() - size.height() + 1.f;
    }

    // Inside the output
    o.fX = std::clamp(o.x(), Float32(rect.x()), Float32(rect.right() - size.width()));
    o.fY = std::clamp(o.y(), Float32(rect.y()), Float32(rect.bottom() - size.height()));

    // Whole points: Kay lays out the scene from the viewport's rounded origin
    const SkIRect viewport { SkIRect::MakeXYWH(Int32(std::lround(o.x())), Int32(std::lround(o.y())), size.width(), size.height()) };
    output.setZoomRect(SkRect::Make(viewport));
    return viewport;
}

void Zoom::ResetAll() noexcept
{
    for (LOutput *o : compositor()->outputs())
    {
        auto *output { static_cast<Output*>(o) };

        if (output->zoomFactor > 1.f)
        {
            output->zoomFactor = 1.f;
            output->repaint();
        }
    }
}
