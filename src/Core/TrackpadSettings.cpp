#include <Core/TrackpadSettings.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <Seat/Seat.h>
#include <CZ/Settings/CZConfigTrackpad.h>
#include <libinput.h>
#include <algorithm>
#include <memory>

namespace
{
struct State
{
    CZConfigTrackpad settings;
    std::unique_ptr<CZFileMonitor> watch;
};

std::unique_ptr<State> s;
}

bool TrackpadSettings::Configure(libinput_device *dev) noexcept
{
    // Touchpads are the devices that can tap
    if (!dev || libinput_device_config_tap_get_finger_count(dev) <= 0)
        return false;

    const CZConfigTrackpad st { s ? s->settings : CZConfigTrackpad() };

    if (libinput_device_config_accel_is_available(dev))
        libinput_device_config_accel_set_speed(dev, st.trackingSpeed);

    // Secondary click: two fingers anywhere, or one in the bottom right corner (if it can)
    const UInt32 methods { libinput_device_config_click_get_methods(dev) };
    const bool corner { st.secondaryClick == CZConfigTrackpad::SecondaryClick::BottomRight && (methods & LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS) };

    if (corner)
        libinput_device_config_click_set_method(dev, LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS);
    else if (methods & LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER)
        libinput_device_config_click_set_method(dev, LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER);

    // Taps: one finger is the primary button, two the secondary one
    libinput_device_config_tap_set_enabled(dev, st.tapToClick ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
    libinput_device_config_tap_set_button_map(dev, LIBINPUT_CONFIG_TAP_MAP_LRM);

    if (libinput_device_config_scroll_has_natural_scroll(dev))
        libinput_device_config_scroll_set_natural_scroll_enabled(dev, st.naturalScrolling);

    // Ignored while typing, and for a moment after it
    if (libinput_device_config_dwt_is_available(dev))
        libinput_device_config_dwt_set_enabled(dev, st.disableWhileTyping ? LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);

    return true;
}

void TrackpadSettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->settings = CZConfigTrackpad::Load();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigTrackpad::FilePath(), [](CZFileMonitor *) {
        s->settings = CZConfigTrackpad::Load();

        // Not while the session is left (another TTY): the devices are configured once back
        if (seat()->enabled())
            GetSeat()->configureInputDevices();
    }, SettingsDebounceMs);
}

void TrackpadSettings::Clear() noexcept
{
    s.reset();
}

bool TrackpadSettings::WorkspaceSwipe() noexcept { return !s || s->settings.workspaceSwipe; }
bool TrackpadSettings::Expose() noexcept { return !s || s->settings.expose; }
bool TrackpadSettings::ShowDesktop() noexcept { return !s || s->settings.showDesktop; }
bool TrackpadSettings::Launchpad() noexcept { return !s || s->settings.launchpad; }
