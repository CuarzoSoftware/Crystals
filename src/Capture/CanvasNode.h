#ifndef CANVASNODE_H
#define CANVASNODE_H

#include <Core/Types.h>
#include <AK/Nodes/AKBakeable.h>
#include <CZ/skia/core/SkCanvas.h>
#include <functional>

/**
 * @brief A node drawn with Skia by a function (the capture interface's custom shapes: the floating
 *        thumbnail, the selection's handles, the camera).
 *
 * Drawn again when resized or after redraw().
 */
class CanvasNode final : public AKBakeable
{
public:
    enum Changes
    {
        CHContent = AKBakeable::CHLast,
        CHLast
    };

    CanvasNode(AKNode *parent = nullptr) noexcept;

    /// Draws it, in logical coordinates (its size), over a transparent background.
    std::function<void(SkCanvas &canvas, SkISize size)> onDraw;

    void redraw() noexcept;

protected:
    void bakeEvent(const AKBakeEvent &event) override;
};

#endif // CANVASNODE_H
