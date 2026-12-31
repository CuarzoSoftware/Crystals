#include <Core/KeyboardSettings.h>
#include <Core/SettingsWatch.h>
#include <Core/Log.h>
#include <Core/CZTimer.h>
#include <Core/CZBusWorker.h>
#include <CZ/Settings/CZConfigKeyboard.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Seat/LKeyboard.h>
#include <systemd/sd-bus.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <unistd.h>

static constexpr const char *UPower { "org.freedesktop.UPower" };
static constexpr const char *KbdPath { "/org/freedesktop/UPower/KbdBacklight" };
static constexpr const char *KbdIface { "org.freedesktop.UPower.KbdBacklight" };

namespace
{
struct Settings
{
    CZConfigKeyboard config;
    std::string layouts, variants; // Empty layouts: not set
};

struct State
{
    Settings applied;
    bool appliedOnce { false };
    std::unique_ptr<CZFileMonitor> watch;

    // The backlight
    std::unique_ptr<CZBusWorker> worker;
    std::unique_ptr<CZTimer> idleTimer;
    std::chrono::steady_clock::time_point lastInput;
    Int32 timeoutSec { 0 };
    bool off { false };          // Turned off by us
    Int32 restore { -1 };        // The brightness to restore (-1: unknown)
};

std::unique_ptr<State> s;
}

static Settings Load() noexcept
{
    Settings st { CZConfigKeyboard::Load(), {}, {} };

    // No layout chosen: the system's (unless the environment sets XKB's default)
    if (st.config.sources.empty() && !getenv("XKB_DEFAULT_LAYOUT"))
        st.config.sources = CZConfigKeyboard::SystemSources();

    st.layouts = CZConfigKeyboard::Layouts(st.config.sources);
    st.variants = CZConfigKeyboard::Variants(st.config.sources);
    return st;
}

/* ----------------------------------------- Backlight ----------------------------------------- */

static void BacklightOff() noexcept
{
    if (s->off || !s->worker)
        return;

    s->off = true;

    // What it is now (the user may have changed it), restored with the next input
    s->worker->run([](sd_bus *bus) -> std::function<void()> {
        Int32 brightness { -1 };

        if (bus)
        {
            sd_bus_message *reply {};

            if (sd_bus_call_method(bus, UPower, KbdPath, KbdIface, "GetBrightness", nullptr, &reply, "") >= 0)
            {
                sd_bus_message_read(reply, "i", &brightness);
                sd_bus_message_unref(reply);
            }

            if (brightness > 0)
                sd_bus_call_method(bus, UPower, KbdPath, KbdIface, "SetBrightness", nullptr, nullptr, "i", 0);
        }

        return [brightness]{
            if (s)
                s->restore = brightness;
        };
    });
}

static void BacklightOn() noexcept
{
    if (!s->off || !s->worker)
        return;

    s->off = false;

    // Restored once the brightness read when turning it off is known (jobs run in order)
    s->worker->run([](sd_bus *) -> std::function<void()> {
        return []{
            if (!s || s->off || s->restore <= 0)
                return;

            const Int32 brightness { s->restore };
            s->restore = -1;
            s->worker->run([brightness](sd_bus *bus) -> std::function<void()> {
                if (bus)
                    sd_bus_call_method(bus, UPower, KbdPath, KbdIface, "SetBrightness", nullptr, nullptr, "i", brightness);
                return {};
            });
        };
    });
}

static void StartIdleTimer() noexcept
{
    if (s->timeoutSec <= 0)
    {
        s->idleTimer->stop();
        BacklightOn();
        return;
    }

    if (!s->worker)
        s->worker = std::make_unique<CZBusWorker>(CZBusWorker::System);

    s->idleTimer->start(UInt32(s->timeoutSec) * 1000);
}

/* ------------------------------------------- Apply ------------------------------------------- */

static void Apply() noexcept
{
    const Settings st { Load() };
    auto *keyboard { seat()->keyboard() };

    if (!s->appliedOnce || st.config.repeatRate != s->applied.config.repeatRate || st.config.repeatDelay != s->applied.config.repeatDelay)
        keyboard->setRepeatInfo(st.config.repeatRate, st.config.repeatDelay);

    if (!st.layouts.empty() && (!s->appliedOnce || st.layouts != s->applied.layouts || st.variants != s->applied.variants))
    {
        // Several: Super+Space switches between them
        const char *options { st.layouts.find(',') != std::string::npos ? "grp:win_space_toggle" : nullptr };

        if (!keyboard->setKeymap(nullptr, nullptr, st.layouts.c_str(), st.variants.c_str(), options))
            Log(CZWarning, CZLN, "Invalid keyboard layouts \"{}\" (variants \"{}\")", st.layouts, st.variants);
    }

    if (st.config.backlightTimeout != s->timeoutSec)
    {
        s->timeoutSec = st.config.backlightTimeout;
        StartIdleTimer();
    }

    s->applied = st;
    s->appliedOnce = true;
}

void KeyboardSettings::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->lastInput = std::chrono::steady_clock::now();

    // Off once the timeout passed since the last input (the timer isn't restarted per event)
    s->idleTimer = std::make_unique<CZTimer>([](CZTimer *timer){
        const auto idle { std::chrono::steady_clock::now() - s->lastInput };
        const auto timeout { std::chrono::seconds(s->timeoutSec) };

        if (s->timeoutSec <= 0)
            return;

        if (idle >= timeout)
            BacklightOff();
        else
            timer->start(UInt32(std::chrono::duration_cast<std::chrono::milliseconds>(timeout - idle).count()) + 1);
    });

    Apply();

    s->watch = std::make_unique<CZFileMonitor>(CZConfigKeyboard::FilePath(), [](CZFileMonitor *) {
        Apply();
    }, SettingsDebounceMs);
}

void KeyboardSettings::Clear() noexcept
{
    if (!s)
        return;

    s->watch.reset();
    s->idleTimer.reset();
    s->worker.reset(); // Waits for the running job
    s.reset();
}

void KeyboardSettings::Activity() noexcept
{
    if (!s || s->timeoutSec <= 0)
        return;

    s->lastInput = std::chrono::steady_clock::now();

    if (s->off)
    {
        BacklightOn();
        s->idleTimer->start(UInt32(s->timeoutSec) * 1000);
    }
    else if (!s->idleTimer->running())
        s->idleTimer->start(UInt32(s->timeoutSec) * 1000);
}
