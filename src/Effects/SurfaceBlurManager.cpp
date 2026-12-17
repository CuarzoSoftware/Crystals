#include <CZ/skia/core/SkRegion.h>
#include <Effects/SurfaceBlurManager.h>
#include <Core/AccessibilitySettings.h>
#include <CZ/Louvre/LCompositor.h>
#include <CZ/Louvre/Roles/LSurface.h>
#include <Roles/Surface.h>
#include <Louvre/Roles/LLayerRole.h>
#include <CZ/Louvre/LClient.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/pathops/SkPathOps.h>

SurfaceBlurManager::SurfaceBlurManager(const void *params) noexcept : LBackgroundBlur(params)
{
    fx.onBlurred.subscribe(this, [this]{ blurred = true; });
}

void SurfaceBlurManager::configureRequest()
{
    configureState(Available() ? State::Enabled : State::Disabled);
}

void SurfaceBlurManager::ApplyAvailability() noexcept
{
    const bool available { !AccessibilitySettings::ReduceTransparency() };
    SetAvailable(available);

    // Crystals' own too (Exposé's bar, the volume HUD, the screenshot UI...): their tint, opaque
    AKBackgroundBlurEffect::SetReduceTransparency(!available);

    // The windows already open too (lvr_background_blur's clients draw without vibrancy then)
    for (LSurface *surface : compositor()->surfaces())
        if (auto *blur { surface->backgroundBlur() }; blur && blur->supported())
            blur->configureState(available ? State::Enabled : State::Disabled);
}

void SurfaceBlurManager::propsChanged(CZBitset<PropChanges> changes, const Props &)
{
    auto &surface { *static_cast<Surface*>(this->surface()) };

    if (changes.has(PropChanges::ColorSchemeChanged))
        fx.setColorScheme(props().colorScheme);

    if (changes.has(PropChanges::RegionChanged))
        fx.setRegion(props().region);

    if (changes.has(PropChanges::MaterialChanged))
        ApplyMaterial(fx, props().material);

    if (changes.has(PropChanges::OpacityChanged))
        updateOpacity();

    if (changes.has(PropChanges::MaskChanged))
        updateClip();

    if (changes.has(PropChanges::StateChanged))
        updateCaptureInside();

    // Shown only with a region: the effect alone would blur the whole surface (its default area),
    // e.g. GTK 4 creates an ext_background_effect_v1 object for every window without ever setting
    // a blur region
    if (changes.has(PropChanges(PropChanges::StateChanged | PropChanges::RegionChanged)))
    {
        if (visible())
            surface.view.view.addBackgroundEffect(&fx);
        else
            surface.view.view.removeBackgroundEffect(&fx);
    }
}

void SurfaceBlurManager::updateCaptureInside() noexcept
{
    // Shell panels (top bar, dock) slide in from outside the screen through the edge they're
    // anchored to: there they blur what they'll be over once inside, not the thin strip already in
    // (see AKBackgroundDamageTracker). Not across: e.g. the top bar slides sideways with its
    // workspace and keeps blurring what's under it.
    const LLayerRole *layer { surface()->layerRole() };

    if (!layer)
    {
        fx.bdt.setCaptureInsideTarget(false, false);
        return;
    }

    const auto anchor { layer->anchor() };
    fx.bdt.setCaptureInsideTarget(anchor.has(CZEdgeLeft) != anchor.has(CZEdgeRight),
                                  anchor.has(CZEdgeTop) != anchor.has(CZEdgeBottom));
}

void SurfaceBlurManager::setCompositorOpacity(SkScalar opacity) noexcept
{
    m_compositorOpacity = std::clamp(opacity, 0.f, 1.f);
    updateOpacity();
}

void SurfaceBlurManager::ApplyMaterial(AKBackgroundBlurEffect &fx, const std::optional<Material> &material) noexcept
{
    if (!material)
    {
        fx.setBlurRadius(AKBackgroundBlurEffect::DefaultBlurRadius);
        fx.setMaterial(CZColorScheme::Light, AKBackgroundBlurEffect::DefaultLightMaterial);
        fx.setMaterial(CZColorScheme::Dark, AKBackgroundBlurEffect::DefaultDarkMaterial);
        return;
    }

    // The client picks it for its current color scheme (it sends a new one when that changes)
    const AKBackgroundBlurEffect::Material m { material->saturation, material->tint };
    fx.setBlurRadius(material->radius); // Clamped by the effect
    fx.setMaterial(CZColorScheme::Light, m);
    fx.setMaterial(CZColorScheme::Dark, m);
}

static SkRRect ToSkRRect(const CZRRect &r) noexcept
{
    const SkVector radii[4] {
        SkVector::Make(r.fRadTL, r.fRadTL), SkVector::Make(r.fRadTR, r.fRadTR),
        SkVector::Make(r.fRadBR, r.fRadBR), SkVector::Make(r.fRadBL, r.fRadBL) };
    SkRRect rrect;
    rrect.setRectRadii(SkRect::Make(static_cast<const SkIRect&>(r)), radii);
    return rrect;
}

void SurfaceBlurManager::updateClip() noexcept
{
    auto &surface { *static_cast<Surface*>(this->surface()) };
    const Int32 radius { surface.view.bottomRadius() };
    const bool clientClip { props().maskType == MaskType::RoundRect ||
                            (props().maskType == MaskType::SVGPath && !props().svgPathMask.isEmpty()) };

    // No rounded corners: the client's clip as is
    if (radius <= 0 || surface.size().isEmpty())
    {
        if (props().maskType == MaskType::RoundRect)
            fx.setRoundRectClip(props().roundRectMask);
        else if (clientClip)
            fx.setPathClip(props().svgPathMask);
        else
            fx.clearClip();
        return;
    }

    // The surface with its bottom corners rounded, like the view
    const CZRRect corners { SkIRect::MakeSize(surface.size()), 0, 0, radius, radius };

    if (!clientClip)
    {
        fx.setRoundRectClip(corners);
        return;
    }

    // Both: their intersection
    SkPath client;

    if (props().maskType == MaskType::RoundRect)
        client.addRRect(ToSkRRect(props().roundRectMask));
    else
        client = props().svgPathMask;

    SkPath ours;
    ours.addRRect(ToSkRRect(corners));

    SkPath clip;

    if (Op(client, ours, kIntersect_SkPathOp, &clip))
        fx.setPathClip(clip);
    else
        fx.setPathClip(client);
}
