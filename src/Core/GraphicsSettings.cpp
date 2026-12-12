#include <Core/GraphicsSettings.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>

static std::string Trim(const std::string &s) noexcept
{
    const auto b { s.find_first_not_of(" \t\r\n") };

    if (b == std::string::npos)
        return {};

    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::filesystem::path GraphicsSettings::FilePath() noexcept
{
    std::filesystem::path dir;

    if (const char *config { getenv("XDG_CONFIG_HOME") }; config && config[0] == '/')
        dir = config;
    else if (const char *home { getenv("HOME") })
        dir = std::filesystem::path(home) / ".config";
    else
        return {};

    return dir / "cz-crystals" / "graphics.conf";
}

std::filesystem::path GraphicsSettings::AppliedPath() noexcept
{
    const char *runtime { getenv("XDG_RUNTIME_DIR") };

    if (!runtime || runtime[0] != '/')
        return {};

    return std::filesystem::path(runtime) / "cz-crystals" / "graphics.conf";
}

GraphicsSettings GraphicsSettings::Load(const std::filesystem::path &path) noexcept
{
    GraphicsSettings s;
    std::ifstream file { path };
    std::string line;

    while (std::getline(file, line))
    {
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        const std::string key { Trim(line.substr(0, eq)) }, value { Trim(line.substr(eq + 1)) };

        if (key == "MainGPU")
            s.mainGPU = value.empty() ? "auto" : value;
        else if (key == "GraphicsAPI")
            s.graphicsAPI = (value == "gl" || value == "vk" || value == "raster") ? value : "auto";
        else if (key == "Buffering")
            s.buffering = std::clamp(std::atoi(value.c_str()), 2, 3);
        else if (key == "DirectScanout")
            s.directScanout = value == "true" || value == "1";
        else if (key == "DRMAPI")
            s.legacyAPI = value == "legacy";
        else if (key == "LegacyCursor")
            s.legacyCursor = value == "true" || value == "1";
    }

    return s;
}

void GraphicsSettings::save(const std::filesystem::path &path) const noexcept
{
    if (path.empty())
        return;

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    // Written aside and renamed: never read half written
    const auto tmp { std::filesystem::path(path).concat(".tmp") };

    {
        std::ofstream file { tmp, std::ios::trunc };

        if (!file)
            return;

        file << "# Written by System Settings (Displays > Graphics), applied by Crystals when the session starts\n"
             << "[Graphics]\n"
             << "MainGPU=" << mainGPU << "\n"
             << "GraphicsAPI=" << graphicsAPI << "\n"
             << "Buffering=" << buffering << "\n"
             << "DirectScanout=" << (directScanout ? "true" : "false") << "\n"
             << "DRMAPI=" << (legacyAPI ? "legacy" : "atomic") << "\n"
             << "LegacyCursor=" << (legacyCursor ? "true" : "false") << "\n";
    }

    std::filesystem::rename(tmp, path, ec);
}

void GraphicsSettings::Apply() noexcept
{
    const GraphicsSettings s { Load(FilePath()) };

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
