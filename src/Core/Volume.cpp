#include <Core/Volume.h>
#include <CZ/Core/Utils/CZProcess.h>
#include <Core/SoundSettings.h>
#include <Core/Crystals.h>
#include <Core/Log.h>
#include <Effects/VolumeHUD.h>
#include <Seat/Output.h>
#include <Louvre/Cursor/LCursor.h>
#include <linux/input-event-codes.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static constexpr float Step { 1.f / 16.f };      // Like macOS: 16 steps
static constexpr UInt32 RepeatDelayMs { 450 };
static constexpr UInt32 RepeatIntervalMs { 90 };
static constexpr UInt32 TimeoutMs { 5000 };       // PipeWire hung: later presses mustn't wait forever
static constexpr const char *FeedbackSound { "/usr/share/sounds/freedesktop/stereo/audio-volume-change.oga" };

// Runs wpctl and returns its output, untranslated (worker thread)
static std::string WpCtl(std::vector<std::string> args) noexcept
{
    args.insert(args.begin(), "wpctl");
    return CZProcess::Run(args, { "LC_ALL=C" }, TimeoutMs).output;
}

/* ------------------------------------------ Volume ------------------------------------------ */

static std::unique_ptr<Volume> s_volume;

Volume &Volume::Get() noexcept
{
    if (!s_volume)
        s_volume.reset(new Volume());

    return *s_volume;
}

void Volume::Clear() noexcept
{
    s_volume.reset();
}

Volume::Volume() noexcept :
    m_hud(std::make_unique<VolumeHUD>())
{
    m_repeat.setCallback([this](CZTimer *timer){
        if (m_repeatKey == 0)
            return;

        run(m_repeatKey == KEY_VOLUMEUP ? Up : Down);
        timer->start(RepeatIntervalMs);
    });

    // The current state, so the first press shows the new level right away.
    m_worker.run([this]() -> CZWorker::Completion {
        const std::string out { WpCtl({ "get-volume", "@DEFAULT_AUDIO_SINK@" }) };
        float level;

        if (sscanf(out.c_str(), "Volume: %f", &level) != 1)
            return {};

        const bool muted { out.find("[MUTED]") != std::string::npos };
        return [this, level, muted]{
            // Unless a key already got the real state.
            if (m_level < 0.f)
            {
                m_level = std::min(level, 1.f);
                m_muted = muted;
            }
        };
    });
}

Volume::~Volume() noexcept = default;

bool Volume::keyEvent(UInt32 keyCode, bool pressed) noexcept
{
    if (keyCode != KEY_VOLUMEUP && keyCode != KEY_VOLUMEDOWN && keyCode != KEY_MUTE)
        return false;

    if (!pressed)
    {
        if (keyCode == m_repeatKey)
        {
            m_repeatKey = 0;
            m_repeat.stop();
        }

        return true;
    }

    if (keyCode == KEY_MUTE)
    {
        run(Mute);
        return true;
    }

    run(keyCode == KEY_VOLUMEUP ? Up : Down);
    m_repeatKey = keyCode;
    m_repeat.start(RepeatDelayMs);
    return true;
}

void Volume::run(Action action) noexcept
{
    // Right away, the expected result (corrected once the real one is read back).
    if (m_level >= 0.f)
    {
        if (action == Mute)
            m_muted = !m_muted;
        else
        {
            m_level = std::clamp(std::round(m_level / Step) * Step + (action == Up ? Step : -Step), 0.f, 1.f);
            m_muted = false;
        }

        m_hud->show(m_level, m_muted, GetCompositor()->colorScheme() == CZColorScheme::Dark);
    }

    m_worker.run([this, action]() -> CZWorker::Completion {
        switch (action)
        {
        case Up:
            WpCtl({ "set-mute", "@DEFAULT_AUDIO_SINK@", "0" });
            WpCtl({ "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", "6.25%+" });
            break;
        case Down:
            WpCtl({ "set-mute", "@DEFAULT_AUDIO_SINK@", "0" });
            WpCtl({ "set-volume", "@DEFAULT_AUDIO_SINK@", "6.25%-" });
            break;
        case Mute:
            WpCtl({ "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle" });
            break;
        }

        // "Volume: 0.45" or "Volume: 0.45 [MUTED]"
        const std::string out { WpCtl({ "get-volume", "@DEFAULT_AUDIO_SINK@" }) };
        float level { -1.f };
        bool muted { false };

        if (sscanf(out.c_str(), "Volume: %f", &level) == 1)
            muted = out.find("[MUTED]") != std::string::npos;
        else
            level = -1.f;

        // How loud it is now (not when silent), unless disabled (System Settings → Sound). At most a
        // few per second while holding the key.
        if (action != Mute && level > 0.f && !muted && access(FeedbackSound, R_OK) == 0 && SoundSettings::Load().volumeFeedback)
        {
            static auto lastSound { std::chrono::steady_clock::time_point() };
            const auto now { std::chrono::steady_clock::now() };

            if (now - lastSound > std::chrono::milliseconds(150))
            {
                lastSound = now;
                CZProcess::SpawnDetached({ "pw-play", FeedbackSound });
            }
        }

        // The HUD follows the desktop's light/dark preference (see Crystals::colorScheme())
        return [this, level, muted]{
            if (level < 0.f)
            {
                Log(CZWarning, CZLN, "Couldn't read the volume (wpctl)");
                return;
            }

            m_level = std::min(level, 1.f);
            m_muted = muted;
            m_hud->show(m_level, m_muted, GetCompositor()->colorScheme() == CZColorScheme::Dark);
        };
    });
}
