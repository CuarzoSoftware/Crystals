#include <Capture/CaptureSettings.h>
#include <CZ/Core/Utils/CZConfigFile.h>
#include <CZ/Core/Utils/CZFileUtils.h>
#include <CZ/Core/Utils/CZPaths.h>
#include <CZ/Core/Utils/CZStringUtils.h>
#include <CZ/XDG/XDGUserDirs.h>
#include <cstdlib>
#include <sstream>

using namespace CZ;
namespace fs = std::filesystem;

static std::optional<bool> ParseBool(const std::string &v) noexcept
{
    if (v == "true" || v == "1" || v == "yes" || v == "YES" || v == "TRUE")
        return true;

    if (v == "false" || v == "0" || v == "no" || v == "NO" || v == "FALSE")
        return false;

    return {};
}

fs::path CaptureSettings::DesktopDir() noexcept
{
    return XDGUserDirs::Get(XDGUserDirs::Desktop);
}

fs::path CaptureSettings::DocumentsDir() noexcept
{
    return XDGUserDirs::Get(XDGUserDirs::Documents);
}

fs::path CaptureSettings::FilePath() noexcept
{
    return CZConfigFile::Path("cz-crystals", "screenshot.conf");
}

fs::path CaptureSettings::locationDir() const noexcept
{
    if (location.empty())
        return DesktopDir();

    if (location == "~")
        return CZPaths::Home();

    if (location.starts_with("~/"))
        return CZPaths::Home() / location.substr(2);

    if (location.front() == '/')
        return location;

    // Relative: to the home folder
    return CZPaths::Home() / location;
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
    const std::string value { CZStringUtils::Trim(rawValue) };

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
        const std::string t { CZStringUtils::Lower(value) };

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

    CZConfigFile::Read(FilePath(), [&s](std::string_view, std::string_view key, const std::string &value) {
        s.set(std::string(key), value);
    });

    return s;
}

bool CaptureSettings::save() const noexcept
{
    std::string text { "# Screenshots and screen recordings (see cz-screencapture defaults)\n" };

    for (const auto &key : Keys())
        text += key + "=" + get(key).value_or("") + "\n";

    return CZFileUtils::Write(FilePath(), text);
}
