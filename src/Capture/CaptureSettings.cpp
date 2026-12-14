#include <Capture/CaptureSettings.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;

static std::string Trim(const std::string &s) noexcept
{
    const auto b { s.find_first_not_of(" \t\r\n") };

    if (b == std::string::npos)
        return {};

    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

static std::optional<bool> ParseBool(const std::string &v) noexcept
{
    if (v == "true" || v == "1" || v == "yes" || v == "YES" || v == "TRUE")
        return true;

    if (v == "false" || v == "0" || v == "no" || v == "NO" || v == "FALSE")
        return false;

    return {};
}

static fs::path Home() noexcept
{
    const char *home { getenv("HOME") };
    return home && home[0] == '/' ? fs::path(home) : fs::path();
}

// An XDG user dir (user-dirs.dirs), home / fallback if unset (or $HOME: "disabled")
static fs::path UserDir(const std::string &key, const char *fallback) noexcept
{
    const fs::path home { Home() };

    if (home.empty())
        return {};

    fs::path configHome { home / ".config" };

    if (const char *env { getenv("XDG_CONFIG_HOME") }; env && env[0] == '/')
        configHome = env;

    const std::string prefix { key + "=" };
    std::ifstream in { configHome / "user-dirs.dirs" };
    std::string line;
    fs::path dir;

    while (std::getline(in, line))
    {
        if (!line.starts_with(prefix))
            continue;

        std::string value { line.substr(prefix.size()) };

        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);

        if (value.starts_with("$HOME"))
            dir = home / value.substr(value.size() > 5 && value[5] == '/' ? 6 : 5);
        else if (!value.empty() && value.front() == '/')
            dir = value;
    }

    if (dir.empty() || dir == home)
        dir = home / fallback;

    return dir;
}

fs::path CaptureSettings::DesktopDir() noexcept
{
    return UserDir("XDG_DESKTOP_DIR", "Desktop");
}

fs::path CaptureSettings::DocumentsDir() noexcept
{
    return UserDir("XDG_DOCUMENTS_DIR", "Documents");
}

fs::path CaptureSettings::FilePath() noexcept
{
    fs::path dir;

    if (const char *config { getenv("XDG_CONFIG_HOME") }; config && config[0] == '/')
        dir = config;
    else if (const fs::path home { Home() }; !home.empty())
        dir = home / ".config";
    else
        return {};

    return dir / "cz-crystals" / "screenshot.conf";
}

fs::path CaptureSettings::locationDir() const noexcept
{
    if (location.empty())
        return DesktopDir();

    if (location == "~")
        return Home();

    if (location.starts_with("~/"))
        return Home() / location.substr(2);

    if (location.front() == '/')
        return location;

    // Relative: to the home folder
    return Home() / location;
}

const std::vector<std::string> &CaptureSettings::Keys() noexcept
{
    static const std::vector<std::string> keys {
        "location", "target", "type", "name", "include-date", "disable-shadow", "show-thumbnail",
        "show-cursor", "show-clicks", "disable-sound", "timer", "audio", "frame-rate",
        "remember-selection", "last-selection", "style" };
    return keys;
}

bool CaptureSettings::ValidType(const std::string &type) noexcept
{
    return type == "png" || type == "jpg" || type == "jpeg" || type == "webp" || type == "tiff" ||
           type == "tif" || type == "bmp" || type == "gif";
}

std::optional<std::string> CaptureSettings::get(const std::string &key) const noexcept
{
    const auto b = [](bool v) { return std::string(v ? "true" : "false"); };

    if (key == "location") return location;
    if (key == "target") return std::string(target == Target::Clipboard ? "clipboard" : target == Target::Preview ? "preview" : "file");
    if (key == "type") return type;
    if (key == "name") return name;
    if (key == "include-date") return b(includeDate);
    if (key == "disable-shadow") return b(disableShadow);
    if (key == "show-thumbnail") return b(showThumbnail);
    if (key == "show-cursor") return b(showCursor);
    if (key == "show-clicks") return b(showClicks);
    if (key == "disable-sound") return b(disableSound);
    if (key == "timer") return std::to_string(timer);
    if (key == "audio") return b(audio);
    if (key == "frame-rate") return frameRate == 0 ? std::string("screen") : std::to_string(frameRate);
    if (key == "remember-selection") return b(rememberSelection);
    if (key == "style") return style;

    if (key == "last-selection")
    {
        if (!lastSelection)
            return std::string();

        const auto &r { *lastSelection };
        return std::to_string(r[0]) + "," + std::to_string(r[1]) + "," + std::to_string(r[2]) + "," + std::to_string(r[3]);
    }

    return {};
}

bool CaptureSettings::set(const std::string &key, const std::string &rawValue) noexcept
{
    const std::string value { Trim(rawValue) };

    const auto setBool = [&](bool &field) {
        const auto v { ParseBool(value) };

        if (v)
            field = *v;

        return v.has_value();
    };

    if (key == "location") { location = value; return true; }
    if (key == "name") { name = value; return true; }
    if (key == "include-date") return setBool(includeDate);
    if (key == "disable-shadow") return setBool(disableShadow);
    if (key == "show-thumbnail") return setBool(showThumbnail);
    if (key == "show-cursor") return setBool(showCursor);
    if (key == "show-clicks") return setBool(showClicks);
    if (key == "disable-sound") return setBool(disableSound);
    if (key == "audio") return setBool(audio);
    if (key == "remember-selection") return setBool(rememberSelection);

    if (key == "target")
    {
        if (value == "file") target = Target::File;
        else if (value == "clipboard") target = Target::Clipboard;
        else if (value == "preview") target = Target::Preview;
        else return false;
        return true;
    }

    if (key == "type")
    {
        std::string t { value };
        std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c){ return std::tolower(c); });

        if (!ValidType(t))
            return false;

        type = t == "jpeg" ? "jpg" : t == "tif" ? "tiff" : t;
        return true;
    }

    if (key == "timer")
    {
        if (value.empty() || value.size() > 4 || value.find_first_not_of("0123456789") != std::string::npos)
            return false;

        const int t { std::atoi(value.c_str()) };

        if (t > 3600)
            return false;

        timer = t;
        return true;
    }

    if (key == "frame-rate")
    {
        if (value == "screen" || value == "0")
            frameRate = 0;
        else if (value == "30" || value == "60")
            frameRate = std::atoi(value.c_str());
        else
            return false;

        return true;
    }

    if (key == "style")
    {
        if (value != "screen" && value != "window" && value != "selection" && value != "record-screen" && value != "record-selection")
            return false;

        style = value;
        return true;
    }

    if (key == "last-selection")
    {
        if (value.empty())
        {
            lastSelection.reset();
            return true;
        }

        std::array<int, 4> r {};
        char c1, c2, c3;
        std::istringstream in { value };

        if (!(in >> r[0] >> c1 >> r[1] >> c2 >> r[2] >> c3 >> r[3]) || c1 != ',' || c2 != ',' || c3 != ',' || r[2] <= 0 || r[3] <= 0)
            return false;

        lastSelection = r;
        return true;
    }

    return false;
}

bool CaptureSettings::reset(const std::string &key) noexcept
{
    const CaptureSettings defaults;
    const auto value { defaults.get(key) };

    if (!value)
        return false;

    return set(key, *value) || key == "location" || key == "name";
}

CaptureSettings CaptureSettings::Load() noexcept
{
    CaptureSettings s;
    std::ifstream file { FilePath() };
    std::string line;

    while (std::getline(file, line))
    {
        const auto eq { line.find('=') };

        if (line.empty() || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
            continue;

        s.set(Trim(line.substr(0, eq)), line.substr(eq + 1));
    }

    return s;
}

bool CaptureSettings::save() const noexcept
{
    const fs::path path { FilePath() };

    if (path.empty())
        return false;

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);

    const fs::path tmp { path.string() + ".tmp" + std::to_string(getpid()) };

    {
        std::ofstream out { tmp, std::ios::trunc };

        if (!out)
            return false;

        out << "# Screenshots and screen recordings (see cz-screencapture defaults)\n";

        for (const auto &key : Keys())
            out << key << "=" << get(key).value_or("") << "\n";

        if (!out.flush())
        {
            fs::remove(tmp, ec);
            return false;
        }
    }

    fs::rename(tmp, path, ec);

    if (ec)
    {
        fs::remove(tmp, ec);
        return false;
    }

    return true;
}
