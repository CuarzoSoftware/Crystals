#ifndef ZOOM_H
#define ZOOM_H

#include <Core/Types.h>
#include <Core/Events/CZPointerScrollEvent.h>
#include <CZ/skia/core/SkRect.h>

class Output;

/**
 * @brief Screen zoom (Accessibility): scrolling while holding a modifier magnifies the screen
 *        under the cursor.
 *
 * Like macOS's "Use scroll gesture with modifier keys to zoom", turned on and its modifier chosen
 * in System Settings (see AccessibilitySettings). Scrolling up zooms in, down zooms out, around the
 * cursor (it stays where it is on screen).
 *
 * Each output has its own zoom (Output::zoomFactor): the part of it magnified (Output::zoomOrigin)
 * is the viewport of its target, scaled to the whole screen (see Output::paintGL()). Nothing else
 * changes: windows, input and the cursor's position are where they were. The cursor is drawn
 * magnified where it lands (see LOutput::setZoomRect()), moves as fast on screen as without zoom
 * (pointer motion is slowed down, see Pointer), and once it reaches an edge of the magnified part,
 * that part moves with it.
 */
class Zoom
{
public:
    static constexpr Float32 MaxFactor { 16.f };

    /// How much each scroll unit (15 per wheel detent) zooms: e^(units * this).
    static constexpr Float32 FactorPerUnit { 0.01f };

    /// Zooms the output under the cursor if turned on and the modifier is held, and returns whether
    /// it did (the event is then not sent to clients).
    static bool ScrollEvent(const CZPointerScrollEvent &e) noexcept;

    /// How much the output under the cursor is magnified (1: not at all).
    static Float32 CursorFactor() noexcept;

    /// The part of @p output to render (its rect() if not zoomed), before rendering it: moved so
    /// the cursor stays inside it. Applied to the output's cursor too (see LOutput::setZoomRect()).
    static SkIRect Viewport(Output &output) noexcept;

    /// Every output back to normal (e.g. turned off).
    static void ResetAll() noexcept;
};

#endif // ZOOM_H
