#include <Core/TabletSettings.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>
#include <memory>

namespace
{
struct State
{
    CZConfigTablet settings;
    std::unique_ptr<CZFileMonitor> watch;
};

std::unique_ptr<State> s;

const CZConfigTablet &Current() noexcept
{
    static const CZConfigTablet defaults;
    return s ? s->settings : defaults;
}
}

const std::string &TabletSettings::Display() noexcept { return Current().display; }
bool TabletSettings::KeepProportions() noexcept { return Current().keepProportions; }

Float32 TabletSettings::Pressure(Float32 measured) noexcept
{
    const auto feel { Float32(Current().tipFeel) };

    // Soft: light presses count more. Firm: less
    return feel == 0.f || measured <= 0.f || measured >= 1.f ? measured : std::pow(measured, std::exp2(feel * 1.5f));
}

const TabletSettings::Action &TabletSettings::PenButton(UInt32 code) noexcept
{
    return code == BTN_STYLUS2 ? Current().upperButton : Current().lowerButton;
}

const TabletSettings::Action &TabletSettings::PadButton(UInt32 index) noexcept
{
    static const Action app {};
    const auto it { Current().padButtons.find(index) };
    return it == Current().padButtons.end() ? app : it->second;
}

void TabletSettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = CZConfigTablet::Load();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigTablet::FilePath(), [](CZFileMonitor *) {
        s->settings = CZConfigTablet::Load();
    }, SettingsDebounceMs);
}

void TabletSettings::Clear() noexcept
{
    s.reset();
}
