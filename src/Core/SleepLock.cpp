#include <Core/SleepLock.h>
#include <Core/SessionLock.h>
#include <Core/Log.h>
#include <Capture/MainQueue.h>
#include <Louvre/LCompositor.h>
#include <Louvre/LLauncher.h>
#include <Louvre/Seat/LOutput.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LPointer.h>
#include <Louvre/Seat/LTablet.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Manager/LSessionLockManager.h>
#include <Scene/Scene.h>
#include <CZ/Core/CZBus.h>
#include <CZ/Core/CZTimer.h>
#include <systemd/sd-bus.h>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

static constexpr const char *Login1 { "org.freedesktop.login1" };
static constexpr const char *Login1Path { "/org/freedesktop/login1" };
static constexpr const char *Login1Manager { "org.freedesktop.login1.Manager" };

namespace
{
struct State
{
    std::shared_ptr<CZBus> bus;
    sd_bus_slot *sleepMatch {};
    sd_bus_slot *inhibitCall {};
    int inhibitFd { -1 };       // Holds logind's sleep back while open
    bool hiding { false };      // The desktop is hidden, waiting for the lock screen (see HidingDesktop())
    bool waitingFrames { false }; // Going to sleep once every output drew a frame hidden
    std::vector<LOutput*> pendingOutputs; // Still to draw it
    CZTimer hideTimeout;        // Sleeps anyway
    CZTimer revealTimeout;      // The lock screen didn't lock: the desktop comes back
    UInt64 sleptAtMs { 0 };     // CLOCK_BOOTTIME, when it went to sleep (0: not asleep)
};

std::unique_ptr<State> s;
}

static UInt64 BootTimeMs() noexcept
{
    timespec ts {};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return UInt64(ts.tv_sec) * 1000 + UInt64(ts.tv_nsec) / 1000000;
}

static std::string Trim(const std::string &str) noexcept
{
    const auto b { str.find_first_not_of(" \t\r\n") };

    if (b == std::string::npos)
        return {};

    return str.substr(b, str.find_last_not_of(" \t\r\n") - b + 1);
}

static std::filesystem::path FilePath() noexcept
{
    if (const char *config { getenv("XDG_CONFIG_HOME") }; config && config[0] == '/')
        return std::filesystem::path(config) / "cz-crystals" / "lockscreen.conf";

    if (const char *home { getenv("HOME") })
        return std::filesystem::path(home) / ".config" / "cz-crystals" / "lockscreen.conf";

    return {};
}

std::optional<UInt32> SleepLock::RequirePasswordAfter() noexcept
{
    std::ifstream file { FilePath() };
    std::string line;
    std::optional<UInt32> after { 0 };

    while (std::getline(file, line))
    {
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        if (Trim(line.substr(0, eq)) != "RequirePasswordAfter")
            continue;

        const std::string value { Trim(line.substr(eq + 1)) };

        if (value == "never" || value == "Never")
            after.reset();
        else
        {
            char *end {};
            const unsigned long seconds { std::strtoul(value.c_str(), &end, 10) };

            if (end != value.c_str() && *end == '\0')
                after = UInt32(std::min<unsigned long>(seconds, UINT32_MAX));
        }
    }

    return after;
}

// Lets logind go on sleeping
static void ReleaseSleep() noexcept
{
    s->waitingFrames = false;
    s->pendingOutputs.clear();
    s->hideTimeout.stop();

    if (s->inhibitFd >= 0)
    {
        close(s->inhibitFd);
        s->inhibitFd = -1;
    }
}

// A delay inhibitor: logind waits for it to be closed after announcing it's going to sleep
static void TakeInhibitor() noexcept
{
    if (!s || !s->bus || s->inhibitFd >= 0 || s->inhibitCall)
        return;

    sd_bus_call_method_async(s->bus->bus(), &s->inhibitCall, Login1, Login1Path, Login1Manager, "Inhibit",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            sd_bus_slot_unref(s->inhibitCall);
            s->inhibitCall = nullptr;

            if (sd_bus_message_is_method_error(m, nullptr))
            {
                Log(CZWarning, CZLN, "Can't delay sleeping (logind's Inhibit): {}", sd_bus_message_get_error(m)->message);
                return 0;
            }

            int fd { -1 };

            // The message owns the fd: kept as a copy
            if (sd_bus_message_read(m, "h", &fd) >= 0 && fd >= 0)
                s->inhibitFd = fcntl(fd, F_DUPFD_CLOEXEC, 3);

            return 0;
        }, nullptr, "ssss", "sleep", "Crystals", "Hides the desktop before sleeping (the screen is locked when it wakes up)", "delay");
}

// Black screens, no input (counted as locked, see SessionLockManager::IsLocked())
static void HideDesktop() noexcept
{
    if (s->hiding || SessionLockManager::IsLocked())
        return;

    s->hiding = true;

    if (Scene *scene { GetScene() })
        scene->setLocked(true);

    // Nothing has the keyboard or the pointer meanwhile (they'd get what's typed)
    seat()->keyboard()->setFocus(nullptr);
    seat()->pointer()->setFocus(nullptr);
    seat()->tablet()->clearFocus();
    compositor()->repaintAllOutputs();
}

// The lock screen didn't lock: the desktop comes back (fading in from black)
static void RevealDesktop() noexcept
{
    if (!s->hiding)
        return;

    s->hiding = false;
    s->revealTimeout.stop();

    if (SessionLockManager::IsLocked())
        return;

    if (Scene *scene { GetScene() })
        scene->setLocked(false);

    seat()->keyboard()->setFocus(seat()->activeToplevel() ? seat()->activeToplevel()->surface() : nullptr);
    compositor()->repaintAllOutputs();
}

static void LaunchLockScreen() noexcept
{
    if (sessionLockManager() && sessionLockManager()->state() != LSessionLockManager::Unlocked)
    {
        // Already locked (by the user, before sleeping): its surfaces just get the keyboard back
        RevealDesktop();
        SessionLockManager::FocusLockSurface();
        return;
    }

    if (LLauncher::launch(SleepLock::LockCommand) <= 0)
    {
        Log(CZWarning, CZLN, "Can't launch {} to lock the session", SleepLock::LockCommand);
        RevealDesktop();
        return;
    }

    s->revealTimeout.start(SleepLock::RevealTimeoutMs);
}

static void GoingToSleep() noexcept
{
    s->sleptAtMs = BootTimeMs();
    const auto after { SleepLock::RequirePasswordAfter() };

    // Hidden before sleeping only if the password is required right away (else maybe when it wakes up)
    if (!after || *after != 0 || SessionLockManager::IsLocked())
    {
        ReleaseSleep();
        return;
    }

    Log(CZInfo, CZLN, "Going to sleep: hiding the desktop first (locked when it wakes up)");
    HideDesktop();
    s->waitingFrames = true;
    s->pendingOutputs = compositor()->outputs();
    s->hideTimeout.start(SleepLock::HideTimeoutMs);

    if (s->pendingOutputs.empty())
        ReleaseSleep();
}

static void WokeUp() noexcept
{
    const UInt64 slept { s->sleptAtMs ? BootTimeMs() - s->sleptAtMs : 0 };
    s->sleptAtMs = 0;
    ReleaseSleep();
    TakeInhibitor(); // For the next time

    // Hidden before sleeping: locked now
    if (s->hiding)
    {
        Log(CZInfo, CZLN, "Woke up: locking the session");
        LaunchLockScreen();
        return;
    }

    if (const auto after { SleepLock::RequirePasswordAfter() }; after && *after > 0 && slept >= UInt64(*after) * 1000 &&
        !SessionLockManager::IsLocked())
    {
        Log(CZInfo, CZLN, "Woke up after {} s asleep: locking the session", slept / 1000);
        HideDesktop();
        LaunchLockScreen();
        return;
    }

    // Locked before sleeping: its surfaces get the keyboard back
    SessionLockManager::FocusLockSurface();
}

void SleepLock::Init() noexcept
{
    if (s)
        return;

    s = std::make_unique<State>();
    s->bus = CZBus::GetOrMakeSystem();
    s->hideTimeout.setCallback([](CZTimer *) {
        if (s && s->waitingFrames)
        {
            Log(CZWarning, CZLN, "The screens didn't redraw in {} ms: going to sleep anyway", HideTimeoutMs);
            ReleaseSleep();
        }
    });
    s->revealTimeout.setCallback([](CZTimer *) {
        if (s && s->hiding)
        {
            Log(CZWarning, CZLN, "{} didn't lock the session in {} ms: showing the desktop", LockCommand, RevealTimeoutMs);
            RevealDesktop();
        }
    });

    if (!s->bus)
    {
        Log(CZWarning, CZLN, "No system bus: the session won't be locked when the computer sleeps");
        return;
    }

    sd_bus_match_signal_async(s->bus->bus(), &s->sleepMatch, Login1, Login1Path, Login1Manager, "PrepareForSleep",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            int start { 0 };

            if (!s || sd_bus_message_read(m, "b", &start) < 0)
                return 0;

            if (start)
                GoingToSleep();
            else
                WokeUp();

            return 0;
        }, nullptr, nullptr);

    TakeInhibitor();
}

void SleepLock::Clear() noexcept
{
    if (!s)
        return;

    ReleaseSleep();
    sd_bus_slot_unref(s->sleepMatch);
    sd_bus_slot_unref(s->inhibitCall);
    s.reset();
}

bool SleepLock::HidingDesktop() noexcept
{
    return s && s->hiding;
}

void SleepLock::LockStateChanged() noexcept
{
    // Locked by the lock screen: it shows from now on
    if (s && s->hiding && sessionLockManager() && sessionLockManager()->state() != LSessionLockManager::Unlocked)
    {
        s->hiding = false;
        s->revealTimeout.stop();
    }
}

void SleepLock::OutputPainted(LOutput *output) noexcept
{
    if (!s || !s->waitingFrames)
        return;

    auto it { std::find(s->pendingOutputs.begin(), s->pendingOutputs.end(), output) };

    if (it == s->pendingOutputs.end())
        return;

    s->pendingOutputs.erase(it);

    if (!s->pendingOutputs.empty())
        return;

    // Done: on the main thread (the bus and the timers live there)
    MainQueue::Post([]{
        if (s && s->waitingFrames && s->pendingOutputs.empty())
        {
            Log(CZInfo, CZLN, "Desktop hidden: going to sleep");
            ReleaseSleep();
        }
    });
}
