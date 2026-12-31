#include <Core/SoundSettings.h>
#include <CZ/Core/Utils/CZPaths.h>
#include <CZ/Core/Utils/CZProcess.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <vector>
#include <unistd.h>

static constexpr const char *SoundThemeDir { "/usr/share/sounds/freedesktop/stereo/" };
static constexpr const char *StartupSound { "service-login" };

std::string SoundSettings::SoundPath(const std::string &name) noexcept
{
    if (name.empty())
        return {};

    if (name[0] == '/')
        return access(name.c_str(), R_OK) == 0 ? name : std::string();

    // Cuarzo's sound theme first, then freedesktop's (which it inherits)
    for (const auto &dir : CZPaths::DataDirs())
        if (const auto path { dir / "sounds/cuarzo/stereo" / (name + ".oga") }; access(path.c_str(), R_OK) == 0)
            return path;

    const std::string path { std::string(SoundThemeDir) + name + ".oga" };
    return access(path.c_str(), R_OK) == 0 ? path : std::string();
}

void SoundSettings::Play(const std::string &path, const std::string &device, float volume) noexcept
{
    if (path.empty() || volume <= 0.f)
        return;

    char volumeStr[16];
    snprintf(volumeStr, sizeof(volumeStr), "%.2f", double(std::clamp(volume, 0.f, 1.f)));
    std::vector<std::string> args { "pw-play", "--volume", volumeStr };

    if (!device.empty())
    {
        args.push_back("--target");
        args.push_back(device);
    }

    args.push_back(path);

    CZProcess::SpawnDetached(std::move(args));
}

void SoundSettings::PlayAlert() noexcept
{
    // Clients may ring it many times in a row (e.g. a key held in an empty text field)
    static std::mutex mutex;
    static auto last { std::chrono::steady_clock::time_point() };

    {
        std::lock_guard lock { mutex };
        const auto now { std::chrono::steady_clock::now() };

        if (now - last < std::chrono::milliseconds(150))
            return;

        last = now;
    }

    const CZConfigSound s { Load() };
    Play(SoundPath(s.sound), s.device, s.volume);
}

void SoundSettings::PlayStartup() noexcept
{
    const CZConfigSound s { Load() };

    if (s.startupSound)
        Play(SoundPath(StartupSound), s.device, s.volume);
}

void SoundSettings::PlayInterfaceSound(const std::string &name) noexcept
{
    const CZConfigSound s { Load() };

    if (s.interfaceSounds)
        Play(SoundPath(name), s.device, s.volume);
}
