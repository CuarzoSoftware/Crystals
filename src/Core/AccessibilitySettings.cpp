#include <Core/AccessibilitySettings.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Seat/LOutput.h>
#include <Effects/Zoom.h>
#include <Effects/SurfaceBlurManager.h>
#include <memory>

namespace
{
struct State
{
    CZConfigAccessibility settings;
    std::unique_ptr<CZFileMonitor> watch;
};

std::unique_ptr<State> s;
}

void AccessibilitySettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = CZConfigAccessibility::Load();
    SurfaceBlurManager::ApplyAvailability();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigAccessibility::FilePath(), [](CZFileMonitor *) {
        const CZConfigAccessibility old { s->settings };
        s->settings = CZConfigAccessibility::Load();

        if (old.onlyNewDamage != s->settings.onlyNewDamage)
            for (LOutput *output : compositor()->outputs())
                output->repaint();

        if (old.reduceTransparency != s->settings.reduceTransparency)
            SurfaceBlurManager::ApplyAvailability();

        // Turned off: the zoomed screens go back to normal
        if (!s->settings.scrollZoom)
            Zoom::ResetAll();
    }, SettingsDebounceMs);
}

void AccessibilitySettings::Clear() noexcept
{
    s.reset();
}

bool AccessibilitySettings::ReduceTransparency() noexcept
{
    return s && s->settings.reduceTransparency;
}

bool AccessibilitySettings::OnlyNewDamage() noexcept
{
    return s && s->settings.onlyNewDamage;
}

bool AccessibilitySettings::DebugShortcuts() noexcept
{
    return !s || s->settings.debugShortcuts;
}

bool AccessibilitySettings::ScrollZoom() noexcept
{
    return s && s->settings.scrollZoom;
}

AccessibilitySettings::Modifier AccessibilitySettings::ZoomModifier() noexcept
{
    return s ? s->settings.zoomModifier : Modifier::Super;
}
