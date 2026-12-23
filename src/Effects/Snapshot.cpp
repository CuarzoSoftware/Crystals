#include <Effects/Snapshot.h>
#include <Effects/ShowDesktop.h>
#include <Roles/ToplevelRole.h>
#include <Roles/Surface.h>
#include <Decorations/SSD.h>
#include <Decorations/SSDTheme.h>
#include <AK/AKScene.h>
#include <AK/AKTarget.h>
#include <AK/Nodes/AKContainer.h>
#include <Ream/RSurface.h>
#include <Ream/RPass.h>
#include <Ream/RPainter.h>
#include <Effects/SurfaceBlurManager.h>
#include <CZ/skia/core/SkCanvas.h>
#include <Louvre/Roles/LLayerRole.h>
#include <Louvre/Seat/LOutput.h>
#include <Louvre/LCompositor.h>
#include <Core/Crystals.h>
#include <Core/Tabs.h>
#include <Core/Workspaces.h>
#include <CZ/skia/core/SkColorFilter.h>
#include <CZ/skia/effects/SkImageFilters.h>
#include <Ream/RImage.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkPath.h>
#include <CZ/skia/core/SkRRect.h>
#include <Louvre/Roles/LSubsurfaceRole.h>
#include <AK/AK.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    // Every cache alive (few: one per window shown through a snapshot)
    std::vector<Snapshot::Cache*> s_caches;

    void Mix(UInt64 &h, Int64 v) noexcept
    {
        h = (h ^ UInt64(v)) * 1099511628211ULL;
    }

    void MixSubsurfaces(UInt64 &h, const Surface &surface) noexcept
    {
        for (const auto *list : { &surface.subsurfacesBelow(), &surface.subsurfacesAbove() })
        {
            Mix(h, -1);

            for (LSubsurfaceRole *role : *list)
            {
                auto *sub { static_cast<Surface*>(role->surface()) };

                if (!sub || !sub->mapped())
                    continue;

                Mix(h, Int64(reinterpret_cast<uintptr_t>(sub)));
                Mix(h, role->localPos().x());
                Mix(h, role->localPos().y());
                Mix(h, sub->size().width());
                Mix(h, sub->size().height());
                Mix(h, Int64(sub->bufferTransform()));
                MixSubsurfaces(h, *sub);
            }
        }
    }

    // Everything that changes how a surface's snapshot looks without the surface drawing
    UInt64 Signature(const Surface &surface, const SkIRect *subsurfaceClip) noexcept
    {
        UInt64 h { 1469598103934665603ULL };
        Mix(h, surface.size().width());
        Mix(h, surface.size().height());
        Mix(h, Int64(surface.bufferTransform()));
        Mix(h, surface.view.bottomRadius());
        Mix(h, Int64(GetCompositor()->colorScheme()));

        if (subsurfaceClip)
        {
            Mix(h, subsurfaceClip->x());
            Mix(h, subsurfaceClip->y());
            Mix(h, subsurfaceClip->width());
            Mix(h, subsurfaceClip->height());
        }

        if (auto *toplevel { static_cast<const ToplevelRole*>(surface.toplevel()) })
        {
            Mix(h, toplevel->ssd() ? 1 : 0);
            Mix(h, toplevel->titlebarHeight());
            Mix(h, Int64(toplevel->state().windowState.get()));
            Mix(h, Int64(std::hash<std::string>{}(toplevel->title())));
            Mix(h, Int64(Tabs::BarSignature(*toplevel)));
        }

        MixSubsurfaces(h, surface);
        return h;
    }

    struct BakeScene
    {
        BakeScene() noexcept
        {
            scene = AKScene::Make();
            scene->setRoot(&root);
            target = scene->makeTarget();
            target->setClearColor(SK_ColorTRANSPARENT);
        }

        std::shared_ptr<AKScene> scene;
        AKContainer root { YGFlexDirectionColumn, false };
        std::shared_ptr<AKTarget> target;
    };

    std::unique_ptr<BakeScene> s_bake;

    // A subsurface's view as it was before being shown in the snapshot (see View())
    struct SubsurfaceState
    {
        Surface *surface;
        bool visible, popups, toplevels, blur;
    };

    // Its mapped subsurfaces (and theirs) are shown: they may be hidden with their window (e.g.
    // Expose::HidesSurface() hides the whole tree), only the root view is shown by View()
    void ShowSubsurfaces(Surface &surface, std::vector<SubsurfaceState> &states) noexcept
    {
        for (const auto *list : { &surface.subsurfacesBelow(), &surface.subsurfacesAbove() })
        {
            for (LSubsurfaceRole *role : *list)
            {
                auto *sub { static_cast<Surface*>(role->surface()) };

                if (!sub || !sub->mapped())
                    continue;

                auto *blur { static_cast<SurfaceBlurManager*>(sub->backgroundBlur()) };
                SurfaceView &v { sub->view };
                states.push_back({ sub, v.visible(), v.popups.visible(), v.toplevels.visible(), blur && blur->fx.visible() });

                // Neither its popups or child windows (placed in global coordinates), nor its blur
                v.popups.setVisible(false);
                v.toplevels.setVisible(false);
                v.setVisible(true);

                if (blur)
                    blur->fx.setVisible(false);

                ShowSubsurfaces(*sub, states);
            }
        }
    }

    void RestoreSubsurfaces(const std::vector<SubsurfaceState> &states) noexcept
    {
        for (const auto &st : states)
        {
            SurfaceView &v { st.surface->view };
            v.popups.setVisible(st.popups);
            v.toplevels.setVisible(st.toplevels);
            v.setVisible(st.visible);

            if (auto *blur { static_cast<SurfaceBlurManager*>(st.surface->backgroundBlur()) })
                blur->fx.setVisible(st.blur);
        }
    }

    // Clips the subsurfaces of @p surface to @p clip (surface coordinates): their containers get its
    // rect (clipping their children), the direct subsurfaces are moved to stay where they were
    void ClipSubsurfaces(Surface &surface, const SkIRect *clip) noexcept
    {
        SurfaceView &view { surface.view };

        for (AKContainer *c : { &view.below, &view.above })
        {
            c->enableChildrenClipping(clip);
            c->layout().setPosition(YGEdgeLeft, clip ? clip->x() : YGUndefined);
            c->layout().setPosition(YGEdgeTop, clip ? clip->y() : YGUndefined);
            c->layout().setWidth(clip ? clip->width() : YGUndefined);
            c->layout().setHeight(clip ? clip->height() : YGUndefined);
        }

        const SkIPoint offset { clip ? SkIPoint::Make(clip->x(), clip->y()) : SkIPoint::Make(0, 0) };

        for (const auto *list : { &surface.subsurfacesBelow(), &surface.subsurfacesAbove() })
        {
            for (LSubsurfaceRole *role : *list)
            {
                auto *sub { static_cast<Surface*>(role->surface()) };

                if (!sub)
                    continue;

                sub->view.layout().setPosition(YGEdgeLeft, role->localPos().x() - offset.x());
                sub->view.layout().setPosition(YGEdgeTop, role->localPos().y() - offset.y());
            }
        }
    }
}

void Snapshot::Clear() noexcept
{
    s_bake.reset();
}

Snapshot::Cache::Cache() noexcept
{
    s_caches.push_back(this);
}

Snapshot::Cache::~Cache()
{
    std::erase(s_caches, this);
}

SkRegion Snapshot::Cache::nodeDamage(SkISize nodeSize) const noexcept
{
    if (full || size.isEmpty() || nodeSize.isEmpty())
        return SkRegion(AK_IRECT_INF);

    // Scaled like the image (a pixel more: it's filtered)
    const SkScalar sx { SkScalar(nodeSize.width()) / SkScalar(size.width()) };
    const SkScalar sy { SkScalar(nodeSize.height()) / SkScalar(size.height()) };
    SkRegion damage;

    for (SkRegion::Iterator it(refreshed); !it.done(); it.next())
    {
        const SkIRect &r { it.rect() };
        damage.op(SkIRect::MakeLTRB(
            Int32(std::floor(r.left() * sx)) - 1, Int32(std::floor(r.top() * sy)) - 1,
            Int32(std::ceil(r.right() * sx)) + 1, Int32(std::ceil(r.bottom() * sy)) + 1), SkRegion::kUnion_Op);
    }

    return damage;
}

void Snapshot::SurfaceDamaged(const LSurface &surface) noexcept
{
    if (s_caches.empty())
        return;

    // Its window: the root of its subsurface tree, and where it is in it
    const LSurface *root { &surface };
    SkIPoint offset { 0, 0 };

    while (root->subsurface() && root->parent())
    {
        offset += root->subsurface()->localPos();
        root = root->parent();
    }

    for (Cache *cache : s_caches)
    {
        if (cache->root != root || !cache->surface)
            continue;

        SkRegion damage { surface.damage() };
        damage.translate(offset.x(), offset.y());
        cache->pending.op(damage, SkRegion::kUnion_Op);
    }
}

SkRect Snapshot::OpaqueRect(ToplevelRole &toplevel) noexcept
{
    auto *surface { static_cast<Surface*>(toplevel.surface()) };

    if (!surface)
        return SkRect::MakeEmpty();

    const SkISize size { surface->size() };
    const Int32 titlebar { toplevel.titlebarHeight() };
    const SkIRect body { SkIRect::MakeWH(size.width(), size.height() - surface->view.bottomRadius()) };

    if (body.isEmpty() || !surface->opaqueRegion().contains(body))
        return SkRect::MakeEmpty();

    const SkScalar h { SkScalar(size.height() + titlebar) };
    return SkRect::MakeLTRB(0.f, SkScalar(titlebar) / h, 1.f, SkScalar(titlebar + body.height()) / h);
}

SkRegion Snapshot::OpaqueRegion(const SkRect &opaque, const SkRect &window) noexcept
{
    if (opaque.isEmpty() || window.isEmpty())
        return {};

    // Inwards (the image is stretched and filtered: its edges blend with what's around)
    const SkIRect rect { SkIRect::MakeLTRB(
        Int32(std::ceil(window.x() + opaque.left() * window.width())) + 1,
        Int32(std::ceil(window.y() + opaque.top() * window.height())) + 1,
        Int32(std::floor(window.x() + opaque.right() * window.width())) - 1,
        Int32(std::floor(window.y() + opaque.bottom() * window.height())) - 1) };

    return rect.isEmpty() ? SkRegion() : SkRegion(rect);
}

// The blur's region (surface coordinates, within the surface), as the client set it last
static SkRegion BlurRegion(const SurfaceBlurManager &blur, const Surface &surface) noexcept
{
    const SkIRect bounds { SkIRect::MakeSize(surface.size()) };
    SkRegion region;

    if (blur.fx.areaType() == AKBackgroundBlurEffect::Region)
        region = blur.fx.region();
    else
        region.setRect(bounds);

    region.op(bounds, SkRegion::kIntersect_Op);
    return region;
}

// Clips @p c to the blur's current shape (the client's mask and the window's rounded corners)
static void ClipToBlurShape(SkCanvas &c, const AKBackgroundBlurEffect &fx) noexcept
{
    if (fx.clipType() == AKBackgroundBlurEffect::RoundRect)
    {
        const CZRRect &r { fx.roundRectClip() };
        const SkVector radii[4] {
            SkVector::Make(r.fRadTL, r.fRadTL), SkVector::Make(r.fRadTR, r.fRadTR),
            SkVector::Make(r.fRadBR, r.fRadBR), SkVector::Make(r.fRadBL, r.fRadBL) };
        SkRRect rrect;
        rrect.setRectRadii(SkRect::Make(static_cast<const SkIRect&>(r)), radii);
        c.clipRRect(rrect, true);
    }
    else if (fx.clipType() == AKBackgroundBlurEffect::Path)
        c.clipPath(fx.pathClip(), true);
}

Snapshot::Blur Snapshot::CaptureBlur(Surface &surface, Int32 scale) noexcept
{
    Blur result;
    auto *blur { static_cast<SurfaceBlurManager*>(surface.backgroundBlur()) };

    if (!blur || !blur->visible())
        return result;

    const SkIRect area { BlurRegion(*blur, surface).getBounds() };

    if (area.isEmpty())
        return result;

    auto image { RSurface::Make(SkISize::Make(area.width() * scale, area.height() * scale), 1, true) };
    auto pass { image ? image->beginPass(RPassCap_Painter | RPassCap_SkCanvas) : nullptr };

    if (!pass)
        return result;

    auto *painter { pass->getPainter() };
    painter->setBlendMode(RBlendMode::Src);
    painter->setColor(SK_ColorTRANSPARENT);
    painter->drawColor(SkRegion(SkIRect::MakeWH(area.width() * scale, area.height() * scale)));

    SkCanvas &c { *pass->getCanvas() };
    c.save();
    c.scale(scale, scale);
    c.translate(-area.x(), -area.y());
    const bool drawn { blur->fx.drawBlurred(c) };
    c.restore();
    pass.reset();

    if (!drawn)
        return result;

    result.image = image->image();
    result.area = area;
    return result;
}

Snapshot::Blur Snapshot::Backdrop(ToplevelRole &toplevel, LOutput *output, Int32 scale) noexcept
{
    Blur result;
    auto *surface { static_cast<Surface*>(toplevel.surface()) };
    auto *blur { surface ? static_cast<SurfaceBlurManager*>(surface->backgroundBlur()) : nullptr };

    if (!output || !blur || !blur->visible() || surface->size().isEmpty())
        return result;

    // Where it is with its workspace in view (the windows of a workspace not shown are moved away
    // together, see Workspaces::ParkOffset()). The blur reaches ~3 sigma beyond: captured too.
    const auto unparked = [](const LSurface *s){ return s->rolePos() - Workspaces::ParkOffset(s) - ShowDesktop::ParkOffset(s); };
    const SkIPoint origin { unparked(surface) };
    const SkIRect rect { SkIRect::MakeXYWH(origin.x(), origin.y(), surface->size().width(), surface->size().height()) };
    const SkScalar sigma { blur->fx.blurRadius() };
    const Int32 pad { SkScalarCeilToInt(sigma * 3.f) };
    const SkIRect area { rect.makeOutset(pad, pad) };

    // Everything at scale 1 whatever the output's: blurred, it shows no more detail (and it's
    // stretched over the window where it's drawn, see View())
    scale = 1;
    const SkISize px { area.width() * scale, area.height() * scale };

    // What's behind it, bottom to top (snapshotted first: no render pass nested in another)
    std::vector<std::pair<std::shared_ptr<RImage>, SkIRect>> layers;

    // The desktop picture (behind every workspace)
    for (LSurface *s : compositor()->layers()[LLayerBackground])
    {
        if (s->parent() || !s->mapped() || !Crystals::IsDesk(s) || s->layerRole()->exclusiveOutput() != output)
            continue;

        // Only the part behind the window
        const SkIRect desk { SkIRect::MakeXYWH(output->pos().x(), output->pos().y(), s->size().width(), s->size().height()) };
        SkIRect part;

        if (!part.intersect(desk, area))
            continue;

        if (auto image { View(*static_cast<Surface*>(s), part.size(), desk.topLeft() - part.topLeft(), scale) })
            layers.emplace_back(image, part);
    }

    // The windows below it in its workspace, where they overlap it
    size_t index;
    const Workspaces *ws { Workspaces::Find(surface, &index) };

    for (LSurface *s : compositor()->layers()[LLayerMiddle])
    {
        if (s == surface)
            break;

        auto *other { static_cast<ToplevelRole*>(s->toplevel()) };
        size_t otherIndex;

        if (!other || s->parent() || !s->mapped() || other->putAway() ||
            Workspaces::Find(s, &otherIndex) != ws || otherIndex != index)
            continue;

        SkIRect margins;
        const Int32 titlebar { other->titlebarHeight() };
        const SkIPoint pos { unparked(s) };
        const SkIRect bounds { SkIRect::MakeXYWH(pos.x(), pos.y() - titlebar, s->size().width(), s->size().height() + titlebar) };

        if (!SkIRect::Intersects(bounds.makeOutset(64, 64), area))
            continue;

        if (auto image { Toplevel(*other, scale, margins) })
            layers.emplace_back(image, SkIRect::MakeLTRB(bounds.left() - margins.left(), bounds.top() - margins.top(),
                                                         bounds.right() + margins.right(), bounds.bottom() + margins.bottom()));
    }

    auto backdrop { RSurface::Make(px, 1, true) };
    auto pass { backdrop ? backdrop->beginPass(RPassCap_Painter | RPassCap_SkCanvas) : nullptr };

    if (!pass)
        return result;

    {
        auto *painter { pass->getPainter() };
        painter->setBlendMode(RBlendMode::Src);
        painter->setColor(SK_ColorBLACK);
        painter->drawColor(SkRegion(SkIRect::MakeSize(px)));
    }

    SkCanvas &c { *pass->getCanvas() };
    c.save();
    c.scale(scale, scale);
    c.translate(-area.x(), -area.y());

    for (const auto &[image, dst] : layers)
        if (auto sk { image->skImage() })
            c.drawImageRect(sk, SkRect::Make(dst), SkSamplingOptions(SkFilterMode::kLinear));

    c.restore();
    pass.reset();

    // Blurred with its material (like AKBackgroundBlurEffect: a Gaussian of sigma blurRadius(),
    // then saturation and tint in one color matrix; both are linear, so the order doesn't matter)
    auto blurred { RSurface::Make(SkISize::Make(rect.width() * scale, rect.height() * scale), 1, true) };
    auto blurPass { blurred ? blurred->beginPass(RPassCap_SkCanvas) : nullptr };
    auto source { backdrop->image() ? backdrop->image()->skImage() : nullptr };

    if (!blurPass || !source)
        return result;

    const auto &mat { blur->fx.material(blur->fx.colorScheme()) };
    const auto m { RImageEffectParams::MakeVibrancyMatrix(mat.saturation, mat.tint) };
    const float matrix[20] {
        m[0], m[1], m[2],  0.f, m[3],
        m[4], m[5], m[6],  0.f, m[7],
        m[8], m[9], m[10], 0.f, m[11],
        0.f,  0.f,  0.f,   1.f, 0.f };

    SkPaint paint;
    paint.setColorFilter(SkColorFilters::Matrix(matrix));
    paint.setImageFilter(SkImageFilters::Blur(sigma * scale, sigma * scale, SkTileMode::kClamp, nullptr));

    SkCanvas &bc { *blurPass->getCanvas() };
    bc.clear(SK_ColorTRANSPARENT);
    bc.drawImage(source, -pad * scale, -pad * scale, SkSamplingOptions(SkFilterMode::kLinear), &paint);
    blurPass.reset();

    result.image = blurred->image();
    result.area = SkIRect::MakeSize(surface->size());
    result.stretch = false;
    return result;
}

std::shared_ptr<RImage> Snapshot::View(Surface &surface, SkISize size, SkIPoint viewPos, Int32 scale,
                                       const SkIRect *subsurfaceClip, const Blur *lastBlur, Cache *cache, SkScalar detail) noexcept
{
    if (size.isEmpty() || surface.size().isEmpty() || !surface.image())
        return nullptr;

    // Pixels per logical unit of the image (nodes are still baked for the output's scale: what they
    // bake is shared with the screen)
    detail = std::clamp(detail, 0.01f, 1.f);
    const SkScalar res { SkScalar(scale) * detail };

    // Kept from the last time: only what it drew since is rendered again (nothing: as is)
    bool reuse { false };
    UInt64 signature { 0 };

    if (cache)
    {
        auto *cacheBlur { static_cast<SurfaceBlurManager*>(surface.backgroundBlur()) };

        if (cacheBlur && cacheBlur->visible())
        {
            // Drawn over its blur (it changes with what's behind): never kept
            cache->surface.reset();
            cache->root = &surface;
            cache->pending.setEmpty();
            cache->refreshed.setEmpty();
            cache->full = true;
            cache = nullptr;
        }
        else
        {
            signature = Signature(surface, subsurfaceClip);
            reuse = cache->surface && cache->root == &surface && cache->size == size && cache->scale == scale &&
                    cache->detail == detail && cache->viewPos == viewPos && cache->signature == signature;

            if (reuse && cache->pending.isEmpty())
            {
                cache->refreshed.setEmpty();
                cache->full = false;
                return cache->surface->image();
            }
        }
    }

    if (!s_bake)
        s_bake = std::make_unique<BakeScene>();

    // Its blurred background as last shown on screen (before rendering anything: see the docs),
    // in buffer pixels like the window captures (see ToplevelRole::imageCaptureFrameRequest())
    auto *blur { static_cast<SurfaceBlurManager*>(surface.backgroundBlur()) };
    const SkISize px { std::max(1, Int32(size.width() * res)), std::max(1, Int32(size.height() * res)) };
    const SkRegion all { SkIRect::MakeSize(px) };
    std::shared_ptr<RSurface> backdrop;

    if (blur && blur->visible())
    {
        backdrop = RSurface::Make(px, 1, true);

        if (auto pass { backdrop ? backdrop->beginPass(RPassCap_Painter | RPassCap_SkCanvas) : nullptr })
        {
            auto *painter { pass->getPainter() };
            painter->setBlendMode(RBlendMode::Src);
            painter->setColor(SK_ColorTRANSPARENT);
            painter->drawColor(all);

            SkCanvas &c { *pass->getCanvas() };
            c.save();
            c.scale(res, res);
            c.translate(viewPos.x(), viewPos.y());
            bool drawn { false };

            if (lastBlur && lastBlur->image)
            {
                // The given one: generated before (stretched over the current region) or
                // precalculated for where it is (see Backdrop())
                const SkRegion region { BlurRegion(*blur, surface) };
                auto skImage { lastBlur->image->skImage() };

                if (!region.isEmpty() && skImage)
                {
                    SkPath area;
                    region.getBoundaryPath(&area);
                    c.clipPath(area);
                    ClipToBlurShape(c, blur->fx);
                    SkPaint paint;
                    paint.setAntiAlias(true);
                    c.drawImageRect(skImage, SkRect::MakeWH(skImage->width(), skImage->height()),
                                    SkRect::Make(lastBlur->stretch ? region.getBounds() : lastBlur->area),
                                    SkSamplingOptions(SkFilterMode::kLinear), &paint, SkCanvas::kFast_SrcRectConstraint);
                    drawn = true;
                }
            }
            else
                drawn = blur->fx.drawBlurred(c);

            c.restore();

            if (!drawn)
                backdrop.reset();
        }
        else
            backdrop.reset();
    }

    auto &aux { *s_bake };
    SurfaceView &view { surface.view };

    // The bar of its tabs over its blur, as last shown too
    const bool bar { Tabs::SnapshotBegins(surface, scale) };

    // Not its blur (see above)
    const bool blurVisible { blur && blur->fx.visible() };

    if (blur)
        blur->fx.setVisible(false);

    // Without its popups and child windows (they aren't part of it)
    AKNode *parent { view.parent() };
    AKNode *next { view.next() };
    const bool wasVisible { view.visible() };
    const bool popupsVisible { view.popups.visible() };
    const bool toplevelsVisible { view.toplevels.visible() };

    view.popups.setVisible(false);
    view.toplevels.setVisible(false);
    view.setVisible(true);

    // With its subsurfaces, clipped if asked
    std::vector<SubsurfaceState> subsurfaces;
    ShowSubsurfaces(surface, subsurfaces);

    if (subsurfaceClip)
        ClipSubsurfaces(surface, subsurfaceClip);

    view.setParent(&aux.root);
    view.layout().setPosition(YGEdgeLeft, viewPos.x());
    view.layout().setPosition(YGEdgeTop, viewPos.y());

    aux.root.layout().setWidth(size.width());
    aux.root.layout().setHeight(size.height());

    auto image { reuse ? cache->surface : RSurface::Make(size, res, true) };
    bool ok { false };

    // Kept: only where it drew (the target's own damage tracking doesn't apply: it's shared, and
    // moving the view in and out damages all of it)
    SkRegion refresh;

    if (reuse)
    {
        cache->pending.translate(viewPos.x(), viewPos.y(), &refresh);

        // Less than a pixel per unit: whole pixels around too (they blend what's next to them)
        if (res < 1.f)
        {
            const Int32 pad { Int32(std::ceil(1.f / res)) + 1 };
            SkRegion padded;

            for (SkRegion::Iterator it(refresh); !it.done(); it.next())
                padded.op(it.rect().makeOutset(pad, pad), SkRegion::kUnion_Op);

            refresh = padded;
        }

        refresh.op(SkIRect::MakeSize(size), SkRegion::kIntersect_Op);
    }

    if (image)
    {
        aux.target->surface = image;
        aux.target->age = 0;
        aux.target->inClip = reuse ? &refresh : nullptr;
        aux.target->setBakedNodesScale(scale);
        ok = aux.scene->render(aux.target);
        aux.target->inClip = nullptr;
        aux.target->surface.reset();
    }

    if (cache)
    {
        cache->pending.setEmpty();

        if (ok && image)
        {
            cache->surface = image;
            cache->root = &surface;
            cache->size = size;
            cache->scale = scale;
            cache->detail = detail;
            cache->viewPos = viewPos;
            cache->signature = signature;
            cache->full = !reuse;

            if (reuse)
                cache->refreshed = refresh;
            else
                cache->refreshed.setRect(SkIRect::MakeSize(size));
        }
        else
        {
            cache->surface.reset();
            cache->refreshed.setEmpty();
            cache->full = true;
        }
    }

    // Back where it was
    if (next && next->parent() == parent)
        view.insertBefore(next);
    else
        view.setParent(parent);

    if (subsurfaceClip)
        ClipSubsurfaces(surface, nullptr);

    RestoreSubsurfaces(subsurfaces);

    view.popups.setVisible(popupsVisible);
    view.toplevels.setVisible(toplevelsVisible);
    view.setVisible(wasVisible);
    view.syncPos();
    view.syncVisibility();

    if (blur)
        blur->fx.setVisible(blurVisible);

    if (bar)
        Tabs::SnapshotEnds(surface);

    if (!ok || !image)
        return nullptr;

    if (!backdrop)
        return image->image();

    // Over its blurred background
    auto pass { backdrop->beginPass(RPassCap_Painter) };

    if (!pass)
        return image->image();

    auto *painter { pass->getPainter() };
    painter->setBlendMode(RBlendMode::SrcOver);
    RDrawImageInfo info {};
    info.image = image->image();
    info.src = SkRect::Make(size);
    info.srcScale = res;
    info.dst = SkIRect::MakeSize(px);
    info.minFilter = info.magFilter = RImageFilter::Linear;
    painter->drawImage(info, &all);
    pass.reset();
    return backdrop->image();
}

std::shared_ptr<RImage> Snapshot::Toplevel(ToplevelRole &toplevel, Int32 scale, SkIRect &margins, const Blur *blur, Cache *cache, SkScalar detail, Int32 above) noexcept
{
    auto *surface { static_cast<Surface*>(toplevel.surface()) };
    const Int32 titlebar { toplevel.titlebarHeight() };

    // The decorations' shadow (when shown, see SSD::update())
    margins.setEmpty();
    const SkISize min { SSD::MinSize() };

    if (toplevel.ssd() && !toplevel.isFullscreen() &&
        surface->size().width() >= min.width() && surface->size().height() >= min.height())
    {
        margins = SSDTheme::Margins(toplevel.isActivated());
    }

    margins.fTop = std::max(margins.top(), above);

    const SkISize size { surface->size().width() + margins.left() + margins.right(),
                         surface->size().height() + titlebar + margins.top() + margins.bottom() };

    // Its subsurfaces clipped to the window: its content (server-side decorations) or its geometry
    // (the client's decorations, without their shadows)
    const SkIRect &geo { toplevel.windowGeometry() };
    const SkIRect clip { (titlebar > 0 || geo.isEmpty()) ? SkIRect::MakeSize(surface->size()) : geo };

    return View(*surface, size, SkIPoint::Make(margins.left(), titlebar + margins.top()), scale, &clip, blur, cache, detail);
}
