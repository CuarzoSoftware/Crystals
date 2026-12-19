/*
 * cz-screencapture: screenshots and screen recordings from the command line, like macOS's
 * screencapture (the same options), through Crystals (see CaptureBus in cz-crystals).
 *
 *   cz-screencapture [-options] [files]
 *   cz-screencapture defaults [read [key] | write <key> <value> | delete <key>]
 */

#include <Capture/CaptureSettings.h>
#include <systemd/sd-bus.h>
#include <getopt.h>
#include <poll.h>
#include <unistd.h>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <array>
#include <chrono>
#include <vector>

namespace fs = std::filesystem;

static constexpr const char *Service { "org.cuarzo.Crystals" };
static constexpr const char *Path { "/org/cuarzo/Crystals" };
static constexpr const char *Interface { "org.cuarzo.Crystals.Screenshot" };

static bool s_showErrors { false }; // -d

static volatile sig_atomic_t s_interrupted { 0 };

static void Usage(FILE *out) noexcept
{
    fputs(
"usage: cz-screencapture [-icMPmwsWxSCUtoaxp] [files]\n"
"  -c         force screen capture to go to the clipboard\n"
"  -b         capture Touch Bar (not supported)\n"
"  -C         capture the cursor as well as the screen. only in non-interactive modes\n"
"  -d         display errors to the user graphically\n"
"  -i         capture screen interactively, by selection or window\n"
"               control key - causes screenshot to go to clipboard\n"
"               space key   - toggle between mouse selection and\n"
"                             window selection modes\n"
"               escape key  - cancels interactive screenshot\n"
"  -m         only capture the main monitor, undefined if -i is set\n"
"  -D<display> screen capture or record from the display specified. -D 1 is main display, -D 2 secondary, etc.\n"
"  -o         in window capture mode, do not capture the shadow of the window\n"
"  -p         screen capture will use the default settings for capture. The files argument will be ignored\n"
"  -M         screen capture output will go to a new Mail message (not supported)\n"
"  -P         screen capture output will open with the default app (images and videos)\n"
"  -I         screen capture output will open in Messages (not supported)\n"
"  -B<app>    screen capture output will open in the app with that desktop entry id\n"
"  -s         only allow mouse selection mode\n"
"  -S         in window capture mode, capture the screen not the window\n"
"  -J<style>  sets the starting of interactive capture\n"
"               selection       - captures screen in selection mode\n"
"               window          - captures screen in window mode\n"
"               video           - records screen in selection mode\n"
"  -t<format> image format to create, default is png (other options include jpg, webp, tiff, bmp, gif)\n"
"  -T<seconds> take the picture after a delay of <seconds>, default is 5\n"
"  -w         only allow window selection mode\n"
"  -W         start interaction in window selection mode\n"
"  -x         do not play sounds\n"
"  -a         do not include windows attached to selected windows\n"
"  -r         do not add dpi meta data to image\n"
"  -l<windowid> capture this window id (see -L)\n"
"  -L         list the windows (their ids) and the displays\n"
"  -R<x,y,w,h> capture screen rect\n"
"  -v         capture video recording of the screen (until Ctrl+C, or -V)\n"
"  -V<seconds> limits video capture to specified seconds\n"
"  -G<id>     captures audio during a video recording using audio source specified by id (only the default one)\n"
"  -g         captures audio during a video recording using default input.\n"
"  -k         show clicks in video recording mode\n"
"  -U         Show interactive toolbar in interactive mode\n"
"  -u         present UI after screencapture\n"
"  files   where to save the screen capture, 1 file per screen\n"
"\n"
"  cz-screencapture defaults [read [key] | write <key> <value> | delete <key>]\n"
"             the settings shared with the screenshot toolbar (like macOS's com.apple.screencapture)\n",
        out);
}

static void Error(const std::string &message) noexcept
{
    fprintf(stderr, "cz-screencapture: %s\n", message.c_str());

    if (s_showErrors)
    {
        const std::string cmd { "notify-send -a Screenshot -h string:desktop-entry:org.cuarzo.Screenshot 'Screenshot' \"$CZ_SC_ERROR\" >/dev/null 2>&1" };
        setenv("CZ_SC_ERROR", message.c_str(), 1);
        [[maybe_unused]] int r = system(cmd.c_str());
    }
}

/* defaults */

static int Defaults(int argc, char **argv) noexcept
{
    CaptureSettings s { CaptureSettings::Load() };
    const std::string verb { argc > 0 ? argv[0] : "read" };

    if (verb == "read")
    {
        if (argc > 1)
        {
            const auto value { s.get(argv[1]) };

            if (!value)
            {
                Error(std::string("unknown key ") + argv[1]);
                return 1;
            }

            printf("%s\n", value->c_str());
            return 0;
        }

        printf("# %s\n", CaptureSettings::FilePath().c_str());

        for (const auto &key : CaptureSettings::Keys())
            printf("%s=%s\n", key.c_str(), s.get(key).value_or("").c_str());

        return 0;
    }

    if (verb == "write" && argc == 3)
    {
        if (!s.set(argv[1], argv[2]))
        {
            Error(std::string("invalid key or value: ") + argv[1] + " " + argv[2]);
            return 1;
        }

        if (!s.save())
        {
            Error("couldn't write " + CaptureSettings::FilePath().string());
            return 1;
        }

        return 0;
    }

    if (verb == "delete" && argc == 2)
    {
        if (!s.reset(argv[1]))
        {
            Error(std::string("unknown key ") + argv[1]);
            return 1;
        }

        if (!s.save())
        {
            Error("couldn't write " + CaptureSettings::FilePath().string());
            return 1;
        }

        return 0;
    }

    Usage(stderr);
    return 1;
}

/* D-Bus */

struct Screen { std::string name; int x, y, w, h; double scale; };
struct Window { std::string id, appId, title; int x, y, w, h; };

static bool ListScreens(sd_bus *bus, std::vector<Screen> &screens) noexcept
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply {};

    if (sd_bus_call_method(bus, Service, Path, Interface, "ListScreens", &error, &reply, "") < 0)
    {
        Error(error.message ? error.message : "Crystals isn't running");
        sd_bus_error_free(&error);
        return false;
    }

    if (sd_bus_message_enter_container(reply, 'a', "(s(iiii)d)") >= 0)
    {
        const char *name;
        Screen s;

        while (sd_bus_message_read(reply, "(s(iiii)d)", &name, &s.x, &s.y, &s.w, &s.h, &s.scale) > 0)
        {
            s.name = name;
            screens.push_back(s);
        }
    }

    sd_bus_message_unref(reply);
    return true;
}

static bool ListWindows(sd_bus *bus, std::vector<Window> &windows) noexcept
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply {};

    if (sd_bus_call_method(bus, Service, Path, Interface, "ListWindows", &error, &reply, "") < 0)
    {
        Error(error.message ? error.message : "Crystals isn't running");
        sd_bus_error_free(&error);
        return false;
    }

    if (sd_bus_message_enter_container(reply, 'a', "(sss(iiii))") >= 0)
    {
        const char *id, *appId, *title;
        Window w;

        while (sd_bus_message_read(reply, "(sss(iiii))", &id, &appId, &title, &w.x, &w.y, &w.w, &w.h) > 0)
        {
            w.id = id;
            w.appId = appId;
            w.title = title;
            windows.push_back(w);
        }
    }

    sd_bus_message_unref(reply);
    return true;
}

// The Capture call's options
struct Options
{
    std::string mode { "screen" };
    std::vector<std::string> screens, files;
    std::optional<std::array<int, 4>> rect;
    std::string window, start, type, openWith;
    bool selectionOnly { false }, windowOnly { false };
    std::optional<bool> clipboard, shadow, cursor, sound, thumbnail, open, audio, clicks;
    unsigned duration { 0 };
};

static int AppendOptions(sd_bus_message *m, const Options &o) noexcept
{
    int r { sd_bus_message_open_container(m, 'a', "{sv}") };

    const auto str = [&](const char *key, const std::string &value) {
        if (r >= 0 && !value.empty())
            r = sd_bus_message_append(m, "{sv}", key, "s", value.c_str());
    };

    const auto boolean = [&](const char *key, const std::optional<bool> &value) {
        if (r >= 0 && value)
            r = sd_bus_message_append(m, "{sv}", key, "b", int(*value));
    };

    const auto strv = [&](const char *key, const std::vector<std::string> &values) {
        if (r < 0 || values.empty())
            return;

        std::vector<char*> v;

        for (const auto &s : values)
            v.push_back(const_cast<char*>(s.c_str()));

        v.push_back(nullptr);

        if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
        if (r >= 0) r = sd_bus_message_append(m, "s", key);
        if (r >= 0) r = sd_bus_message_open_container(m, 'v', "as");
        if (r >= 0) r = sd_bus_message_append_strv(m, v.data());
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
    };

    str("mode", o.mode);
    str("window", o.window);
    str("start", o.start);
    str("type", o.type);
    str("open_with", o.openWith);
    strv("screens", o.screens);
    strv("files", o.files);
    boolean("clipboard", o.clipboard);
    boolean("shadow", o.shadow);
    boolean("cursor", o.cursor);
    boolean("sound", o.sound);
    boolean("thumbnail", o.thumbnail);
    boolean("open", o.open);
    boolean("audio", o.audio);
    boolean("clicks", o.clicks);

    if (o.selectionOnly) boolean("selection_only", true);
    if (o.windowOnly) boolean("window_only", true);

    if (r >= 0 && o.rect)
        r = sd_bus_message_append(m, "{sv}", "rect", "(iiii)", (*o.rect)[0], (*o.rect)[1], (*o.rect)[2], (*o.rect)[3]);

    if (r >= 0 && o.duration > 0)
        r = sd_bus_message_append(m, "{sv}", "duration", "u", o.duration);

    if (r >= 0)
        r = sd_bus_message_close_container(m);

    return r;
}

struct CallState
{
    bool done { false };
    int status { 1 };
};

static int OnReply(sd_bus_message *reply, void *userdata, sd_bus_error *) noexcept
{
    auto &state { *static_cast<CallState*>(userdata) };
    state.done = true;

    if (sd_bus_message_is_method_error(reply, nullptr))
    {
        const sd_bus_error *e { sd_bus_message_get_error(reply) };

        // Cancelled by the user: nothing to say (like macOS)
        if (!(e && e->name && strcmp(e->name, "org.cuarzo.Crystals.Screenshot.Cancelled") == 0))
            Error(e && e->message ? e->message : "failed");

        state.status = 1;
        return 0;
    }

    state.status = 0;
    return 0;
}

// Calls Capture and waits for its answer. Ctrl+C stops a recording or cancels the interface
static int Capture(sd_bus *bus, const Options &o) noexcept
{
    sd_bus_message *call {};
    int r { sd_bus_message_new_method_call(bus, &call, Service, Path, Interface, "Capture") };

    if (r >= 0)
        r = AppendOptions(call, o);

    CallState state;

    if (r >= 0)
        r = sd_bus_call_async(bus, nullptr, call, OnReply, &state, UINT64_MAX);

    sd_bus_message_unref(call);

    if (r < 0)
    {
        Error(std::string("couldn't call Crystals: ") + strerror(-r));
        return 1;
    }

    struct sigaction sa {};
    sa.sa_handler = [](int){ s_interrupted = 1; };
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    bool interruptSent { false };

    while (!state.done)
    {
        if (s_interrupted && !interruptSent)
        {
            interruptSent = true;
            const char *method { o.mode == "video" ? "StopRecording" : "Cancel" };
            sd_bus_call_method_async(bus, nullptr, Service, Path, Interface, method, nullptr, nullptr, "");
        }

        r = sd_bus_process(bus, nullptr);

        if (r < 0)
        {
            Error(std::string("lost the connection to the session bus: ") + strerror(-r));
            return 1;
        }

        if (r > 0)
            continue;

        r = sd_bus_wait(bus, 200000);

        if (r < 0 && r != -EINTR)
        {
            Error(std::string("lost the connection to the session bus: ") + strerror(-r));
            return 1;
        }
    }

    return state.status;
}

static std::string Absolute(const std::string &file) noexcept
{
    std::error_code ec;
    const fs::path abs { fs::absolute(file, ec) };
    return ec ? file : abs.lexically_normal().string();
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "defaults") == 0)
        return Defaults(argc - 2, argv + 2);

    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0))
    {
        Usage(stdout);
        return 0;
    }

    bool clipboard { false }, cursor { false }, interactive { false }, mainOnly { false }, noShadow { false };
    bool useDefaults { false }, open { false }, selectionOnly { false }, screenNotWindow { false };
    bool windowOnly { false }, startWindow { false }, noSound { false }, video { false }, audio { false };
    bool clicks { false }, toolbar { false }, thumbnail { false }, list { false };
    int display { 0 }, delay { 0 }, videoSeconds { 0 };
    std::string openWith, style, type, window;
    std::optional<std::array<int, 4>> rect;

    int opt;
    opterr = 0;

    while ((opt = getopt(argc, argv, "abcCdD:hiImMoPpB:sSJ:t:T:wWxrl:LR:vV:G:gkUu")) != -1)
    {
        switch (opt)
        {
        case 'a': case 'r': break; // Nothing attached to windows; no metadata either way
        case 'b': Error("there's no Touch Bar"); return 1;
        case 'c': clipboard = true; break;
        case 'C': cursor = true; break;
        case 'd': s_showErrors = true; break;
        case 'D':
            display = std::atoi(optarg);

            if (display < 1)
            {
                Error("invalid display number");
                return 1;
            }
            break;
        case 'i': interactive = true; break;
        case 'm': mainOnly = true; break;
        case 'o': noShadow = true; break;
        case 'p': useDefaults = true; break;
        case 'M': Error("-M: sending to Mail isn't supported, ignored"); break;
        case 'I': Error("-I: sending to Messages isn't supported, ignored"); break;
        case 'P': open = true; break;
        case 'B': openWith = optarg; open = true; break;
        case 's': selectionOnly = true; break;
        case 'S': screenNotWindow = true; break;
        case 'J': style = optarg; break;
        case 't': type = optarg; break;
        case 'T': delay = std::max(0, std::atoi(optarg)); break;
        case 'w': windowOnly = true; break;
        case 'W': startWindow = true; break;
        case 'x': noSound = true; break;
        case 'l': window = optarg; break;
        case 'L': list = true; break;
        case 'R':
        {
            std::array<int, 4> r {};

            if (sscanf(optarg, "%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) != 4 || r[2] <= 0 || r[3] <= 0)
            {
                Error("invalid rect, expected -R<x,y,w,h>");
                return 1;
            }

            rect = r;
            break;
        }
        case 'v': video = true; break;
        case 'V': video = true; videoSeconds = std::max(0, std::atoi(optarg)); break;
        case 'G': audio = true; break; // Only the default input
        case 'g': audio = true; break;
        case 'k': clicks = true; break;
        case 'U': toolbar = true; break;
        case 'u': thumbnail = true; break;
        case 'h': Usage(stdout); return 0;
        default:
            Usage(stderr);
            return 1;
        }
    }

    std::vector<std::string> files;

    for (int i = optind; i < argc; i++)
        files.push_back(Absolute(argv[i]));

    if (!type.empty())
    {
        for (auto &c : type)
            c = char(std::tolower((unsigned char)c));

        if (!CaptureSettings::ValidType(type))
        {
            Error("unsupported format " + type + " (png, jpg, webp, tiff, bmp, gif)");
            return 1;
        }
    }

    // -p: where the settings say (files ignored)
    if (useDefaults)
        files.clear();

    if (files.empty() && !clipboard && !useDefaults && !toolbar && !list)
    {
        Error("no file specified");
        Usage(stderr);
        return 1;
    }

    sd_bus *bus {};

    if (const int r { sd_bus_open_user(&bus) }; r < 0)
    {
        Error(std::string("couldn't connect to the session bus: ") + strerror(-r));
        return 1;
    }

    std::vector<Screen> screens;

    if (!ListScreens(bus, screens))
        return 1;

    if (list)
    {
        std::vector<Window> windows;

        if (!ListWindows(bus, windows))
            return 1;

        printf("Displays:\n");

        for (size_t i = 0; i < screens.size(); i++)
            printf("  %zu  %-12s %dx%d at %d,%d (scale %g)\n", i + 1, screens[i].name.c_str(), screens[i].w, screens[i].h, screens[i].x, screens[i].y, screens[i].scale);

        printf("Windows (-l <id>):\n");

        for (const auto &w : windows)
            printf("  %s  %s — %s  %dx%d at %d,%d\n", w.id.c_str(), w.appId.c_str(), w.title.c_str(), w.w, w.h, w.x, w.y);

        sd_bus_unref(bus);
        return 0;
    }

    Options o;

    if (clipboard) o.clipboard = true;
    if (cursor) o.cursor = true;
    if (noShadow) o.shadow = false;
    if (noSound) o.sound = false;
    if (open) o.open = true;
    if (thumbnail) o.thumbnail = true;
    o.openWith = openWith;
    o.type = type;
    o.files = files;

    // -p: the settings' thumbnail too
    if (useDefaults && !thumbnail)
        o.thumbnail = CaptureSettings::Load().showThumbnail;

    // Displays: -m the main one (the first), -D the nth
    if (display > 0)
    {
        if (size_t(display) > screens.size())
        {
            Error("invalid display number " + std::to_string(display));
            sd_bus_unref(bus);
            return 1;
        }

        o.screens = { screens[size_t(display) - 1].name };
    }
    else if (mainOnly && !screens.empty())
        o.screens = { screens.front().name };

    if (toolbar)
    {
        o.mode = "toolbar";

        if (!style.empty())
            o.start = style;
    }
    else if (interactive || selectionOnly || windowOnly || startWindow || !style.empty())
    {
        if (style == "video")
        {
            o.mode = "toolbar";
            o.start = "video";
        }
        else
        {
            o.mode = "interactive";
            o.start = (startWindow || windowOnly || style == "window") ? "window" : "selection";
            o.selectionOnly = selectionOnly;
            o.windowOnly = windowOnly;
        }
    }
    else if (video)
    {
        o.mode = "video";
        o.duration = unsigned(videoSeconds);

        if (audio) o.audio = true;
        if (clicks) o.clicks = true;

        // A single display: the cursor's unless -D / -m
        if (rect)
            o.rect = rect;
    }
    else if (!window.empty())
    {
        // -S: the window's rect, from the screen (what's in front of it too)
        if (screenNotWindow)
        {
            std::vector<Window> windows;

            if (!ListWindows(bus, windows))
                return 1;

            for (const auto &w : windows)
                if (w.id == window)
                    o.rect = std::array<int, 4> { w.x, w.y, w.w, w.h };

            if (!o.rect)
            {
                Error("no window with id " + window + " (see -L)");
                sd_bus_unref(bus);
                return 1;
            }

            o.mode = "rect";
        }
        else
        {
            o.mode = "window";
            o.window = window;
        }
    }
    else if (rect)
    {
        o.mode = "rect";
        o.rect = rect;
    }

    if (delay > 0)
        std::this_thread::sleep_for(std::chrono::seconds(delay));

    const int status { Capture(bus, o) };
    sd_bus_flush_close_unref(bus);
    return status;
}
