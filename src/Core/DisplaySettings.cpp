#include <Core/DisplaySettings.h>
#include <Core/OutputConfig.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <Seat/Seat.h>
#include <CZ/Settings/CZConfigDisplays.h>
#include <CZ/Louvre/Seat/LOutput.h>
#include <memory>

namespace
{
struct State
{
    CZConfigDisplays settings;
    std::unique_ptr<CZFileMonitor> watch;
};

std::unique_ptr<State> s;
}

void DisplaySettings::Apply(LOutput *output) noexcept
{
    if (!s || !output)
        return;

    const bool enabled { s->settings.oversampled(OutputConfig::DisplayId(output)) };

    if (output->oversamplingEnabled() != enabled)
    {
        Log(CZInfo, CZLN, "Oversampling {} on {}", enabled ? "enabled" : "disabled", output->name());
        output->enableOversampling(enabled); // Repaints it if it uses a fractional scale
    }
}

static void ApplyAll() noexcept
{
    for (LOutput *o : seat()->outputs())
        DisplaySettings::Apply(o);
}

void DisplaySettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = CZConfigDisplays::Load();
    ApplyAll();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigDisplays::FilePath(), [](CZFileMonitor *) {
        s->settings = CZConfigDisplays::Load();
        ApplyAll();
    }, SettingsDebounceMs);
}

void DisplaySettings::Clear() noexcept
{
    s.reset();
}
