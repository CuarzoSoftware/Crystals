#include <Core/GraphicsSettings.h>
#include <cstdlib>

void GraphicsSettings::Apply() noexcept
{
    const CZConfigGraphics s { Load() };

    // Only where the session didn't set them already (overwrite = 0)
    if (s.mainGPU != "auto")
        setenv("CZ_SRM_MAIN_DEVICE", s.mainGPU.c_str(), 0);

    if (s.graphicsAPI == "gl")
        setenv("CZ_REAM_GAPI", "GL", 0);
    else if (s.graphicsAPI == "vk")
        setenv("CZ_REAM_GAPI", "VK", 0);
    else if (s.graphicsAPI == "raster")
        setenv("CZ_REAM_GAPI", "RS", 0);

    setenv("CZ_SRM_BUFFERING", std::to_string(s.buffering).c_str(), 0);

    if (!s.directScanout)
        setenv("CZ_SRM_DISABLE_DIRECT_SCANOUT", "1", 0);

    if (s.legacyAPI)
        setenv("CZ_SRM_FORCE_LEGACY_API", "1", 0);

    setenv("CZ_SRM_FORCE_LEGACY_CURSOR", s.legacyCursor ? "1" : "0", 0);

    // What this session runs with (see System Settings)
    s.save(AppliedPath());
}
