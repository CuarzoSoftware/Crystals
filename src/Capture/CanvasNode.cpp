#include <Capture/CanvasNode.h>
#include <AK/Events/AKBakeEvent.h>
#include <Ream/RPass.h>

CanvasNode::CanvasNode(AKNode *parent) noexcept : AKBakeable(parent)
{
    const SkRegion empty;
    setInputRegion(&empty);
}

void CanvasNode::redraw() noexcept
{
    addChange(CHContent);
}

void CanvasNode::bakeEvent(const AKBakeEvent &e)
{
    if (e.damage.isEmpty() && !e.changes.test(CHContent))
        return;

    const SkISize size { worldRect().size() };
    auto pass { e.surface->beginPass(RPassCap_SkCanvas) };

    if (!pass)
        return;

    auto *c { pass->getCanvas() };
    c->save();
    c->clipIRect(SkIRect::MakeSize(size));
    c->clear(SK_ColorTRANSPARENT);

    if (onDraw)
        onDraw(*c, size);

    c->restore();
    e.damage.op(SkIRect::MakeSize(size), SkRegion::kUnion_Op);
}
