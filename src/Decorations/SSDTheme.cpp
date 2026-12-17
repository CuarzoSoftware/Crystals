#include <Decorations/SSDTheme.h>
#include <Ream/RImage.h>
#include <algorithm>

namespace SSDTheme
{

static std::map<std::tuple<Int32, bool, bool>, Shadow> s_shadows;
static std::map<std::tuple<Int32, bool>, std::shared_ptr<RImage>> s_corners;

static AKTheme::WindowShadow ShadowStyle(bool active, bool dark) noexcept
{
    AKTheme::WindowShadow shadow;
    shadow.dark = dark;

    if (!active)
    {
        shadow.radius = AKTheme::WindowShadowInactiveRadius;
        shadow.offset.fY = AKTheme::WindowShadowInactiveOffsetY;
    }

    return shadow;
}

SkIRect Margins(bool active) noexcept
{
    return ShadowStyle(active, false).margins();
}

const Shadow &ShadowAsset(Int32 scale, bool active, bool dark) noexcept
{
    scale = std::max(1, scale);
    const auto key { std::make_tuple(scale, active, dark) };

    if (auto it { s_shadows.find(key) }; it != s_shadows.end())
        return it->second;

    Shadow &shadow { s_shadows[key] };
    const auto style { ShadowStyle(active, dark) };
    const SkIRect m { style.margins() };

    // The smallest frame whose middle row and column can be stretched: everything else is
    const SkISize frame { style.minSize() };
    shadow.center = SkIRect::MakeXYWH(m.fLeft + frame.width() / 2, m.fTop + frame.height() / 2, 1, 1);
    shadow.image = theme()->windowShadow(scale, frame, style); // Shared with apps (AssetBroker)
    return shadow;
}

std::shared_ptr<RImage> CornerMask(Int32 scale, bool left) noexcept
{
    scale = std::max(1, scale);
    const auto key { std::make_tuple(scale, left) };

    if (auto it { s_corners.find(key) }; it != s_corners.end())
        return it->second;

    auto image { theme()->windowCornerMask(scale, BorderRadius, left, false) }; // Shared with apps

    if (image)
        s_corners[key] = image;

    return image;
}

void Clear() noexcept
{
    s_shadows.clear();
    s_corners.clear();
}

}
