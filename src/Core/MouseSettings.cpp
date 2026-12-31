#include <Core/MouseSettings.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <Seat/Seat.h>
#include <CZ/Settings/CZConfigMouse.h>
#include <libinput.h>
#include <algorithm>
#include <memory>

namespace
{
struct State
{
    CZConfigMouse settings;
    std::unique_ptr<CZFileMonitor> watch;
};

std::unique_ptr<State> s;
}

void MouseSettings::Configure(libinput_device *dev) noexcept
{
    if (!dev || !libinput_device_has_capability(dev, LIBINPUT_DEVICE_CAP_POINTER))
        return;

    const CZConfigMouse st { s ? s->settings : CZConfigMouse() };

    if (libinput_device_config_accel_is_available(dev))
        libinput_device_config_accel_set_speed(dev, st.trackingSpeed);

    if (libinput_device_config_scroll_has_natural_scroll(dev))
        libinput_device_config_scroll_set_natural_scroll_enabled(dev, st.naturalScrolling);
}

void MouseSettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = CZConfigMouse::Load();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigMouse::FilePath(), [](CZFileMonitor *) {
        s->settings = CZConfigMouse::Load();

        // Not while the session is left (another TTY): the devices are configured once back
        if (seat()->enabled())
            GetSeat()->configureInputDevices();
    }, SettingsDebounceMs);
}

void MouseSettings::Clear() noexcept
{
    s.reset();
}

Float32 MouseSettings::ScrollSpeed() noexcept
{
    return s ? Float32(s->settings.scrollSpeed) : 1.f;
}
