#include <Capture/CaptureBus.h>
#include <Capture/CaptureSettings.h>
#include <Capture/CaptureUI.h>
#include <Capture/Screenshot.h>
#include <Capture/ScreenRecorder.h>
#include <Core/Log.h>
#include <Core/ShellBus.h>
#include <Roles/ToplevelRole.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LOutput.h>
#include <systemd/sd-bus.h>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    constexpr const char *Path { "/org/cuarzo/Crystals" };
    constexpr const char *Interface { "org.cuarzo.Crystals.Screenshot" };
    constexpr const char *ErrorCancelled { "org.cuarzo.Crystals.Screenshot.Cancelled" };
    constexpr const char *ErrorFailed { "org.cuarzo.Crystals.Screenshot.Failed" };

    sd_bus_slot *s_object {};

    struct Options
    {
        std::string mode { "screen" };
        std::vector<std::string> screens, files;
        std::optional<SkIRect> rect;
        std::string window, start { "selection" }, type, openWith;
        bool selectionOnly { false }, windowOnly { false }, startSet { false };
        std::optional<bool> clipboard, shadow, cursor, sound, thumbnail, open, audio, clicks;
        UInt32 duration { 0 };
    };

    bool SameUser(sd_bus_message *m) noexcept
    {
        sd_bus_creds *creds { nullptr };
        uid_t uid { 0 };
        const bool ok { sd_bus_query_sender_creds(m, SD_BUS_CREDS_EUID, &creds) >= 0 && sd_bus_creds_get_euid(creds, &uid) >= 0 };
        sd_bus_creds_unref(creds);
        return ok && uid == geteuid();
    }

    int ReadStrv(sd_bus_message *m, std::vector<std::string> &out) noexcept
    {
        char **strv { nullptr };
        const int r { sd_bus_message_read_strv(m, &strv) };

        if (r < 0)
            return r;

        for (char **s = strv; s && *s; s++)
        {
            out.emplace_back(*s);
            free(*s);
        }

        free(strv);
        return r;
    }

    int ReadOptions(sd_bus_message *m, Options &o, sd_bus_error *error) noexcept
    {
        int r { sd_bus_message_enter_container(m, 'a', "{sv}") };

        if (r < 0)
            return r;

        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0)
        {
            const char *key {};

            if ((r = sd_bus_message_read(m, "s", &key)) < 0)
                return r;

            const char *contents {};
            char type {};

            if ((r = sd_bus_message_peek_type(m, &type, &contents)) < 0)
                return r;

            if ((r = sd_bus_message_enter_container(m, 'v', contents)) < 0)
                return r;

            const std::string k { key ? key : "" };
            const std::string sig { contents ? contents : "" };

            const auto readBool = [&](std::optional<bool> &field) -> int {
                if (sig != "b")
                    return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "%s must be a boolean", key);

                int v {};
                const int rr { sd_bus_message_read(m, "b", &v) };
                field = v != 0;
                return rr;
            };

            const auto readString = [&](std::string &field) -> int {
                if (sig != "s")
                    return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "%s must be a string", key);

                const char *v {};
                const int rr { sd_bus_message_read(m, "s", &v) };
                field = v ? v : "";
                return rr;
            };

            if (k == "mode") r = readString(o.mode);
            else if (k == "start") { r = readString(o.start); o.startSet = true; }
            else if (k == "window") r = readString(o.window);
            else if (k == "type") r = readString(o.type);
            else if (k == "open_with") r = readString(o.openWith);
            else if (k == "clipboard") r = readBool(o.clipboard);
            else if (k == "shadow") r = readBool(o.shadow);
            else if (k == "cursor") r = readBool(o.cursor);
            else if (k == "sound") r = readBool(o.sound);
            else if (k == "thumbnail") r = readBool(o.thumbnail);
            else if (k == "open") r = readBool(o.open);
            else if (k == "audio") r = readBool(o.audio);
            else if (k == "clicks") r = readBool(o.clicks);
            else if (k == "selection_only" || k == "window_only")
            {
                std::optional<bool> v;
                r = readBool(v);
                (k == "selection_only" ? o.selectionOnly : o.windowOnly) = v.value_or(false);
            }
            else if ((k == "screens" || k == "files") && sig == "as")
                r = ReadStrv(m, k == "screens" ? o.screens : o.files);
            else if (k == "rect" && sig == "(iiii)")
            {
                Int32 x, y, w, h;
                r = sd_bus_message_read(m, "(iiii)", &x, &y, &w, &h);
                o.rect = SkIRect::MakeXYWH(x, y, w, h);
            }
            else if (k == "duration" && sig == "u")
                r = sd_bus_message_read(m, "u", &o.duration);
            else
                r = sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "Unknown option %s (%s)", key, contents);

            if (r < 0)
                return r;

            if ((r = sd_bus_message_exit_container(m)) < 0 || (r = sd_bus_message_exit_container(m)) < 0)
                return r;
        }

        if (r < 0)
            return r;

        return sd_bus_message_exit_container(m);
    }

    // Answers a Capture call once done
    struct Call
    {
        sd_bus_message *m;
        explicit Call(sd_bus_message *message) noexcept : m(sd_bus_message_ref(message)) {}
        ~Call() { sd_bus_message_unref(m); }

        void reply(const Screenshot::Result &result) noexcept
        {
            if (!ShellBus::Bus())
                return;

            if (!result.ok)
            {
                const bool cancelled { result.error == "cancelled" || result.error == "deleted" };
                sd_bus_reply_method_errorf(m, cancelled ? ErrorCancelled : ErrorFailed, "%s", result.error.c_str());
                sd_bus_flush(ShellBus::Bus());
                return;
            }

            sd_bus_message *reply {};

            if (sd_bus_message_new_method_return(m, &reply) >= 0)
            {
                std::vector<char*> strv;

                for (const auto &p : result.paths)
                    strv.push_back(const_cast<char*>(p.c_str()));

                strv.push_back(nullptr);
                sd_bus_message_append_strv(reply, strv.data());
                sd_bus_send(nullptr, reply, nullptr);
                sd_bus_message_unref(reply);
            }

            sd_bus_flush(ShellBus::Bus());
        }
    };

    ToplevelRole *FindWindow(const std::string &id) noexcept
    {
        for (LSurface *s : compositor()->surfaces())
            if (s->toplevel() && s->mapped() && s->toplevel()->foreignToplevelListIdentifier() == id)
                return static_cast<ToplevelRole*>(s->toplevel());

        return nullptr;
    }

    // The window's rect (title bar included), global coordinates
    SkIRect WindowRect(ToplevelRole &t) noexcept
    {
        const LSurface &s { *t.surface() };
        const Int32 titlebar { t.titlebarHeight() };

        if (t.ssd() || titlebar > 0)
            return SkIRect::MakeXYWH(s.pos().x(), s.pos().y(), s.size().width(), s.size().height() + titlebar);

        const SkIRect &geo { t.windowGeometry() };
        return SkIRect::MakeXYWH(s.pos().x(), s.pos().y(), geo.isEmpty() ? s.size().width() : geo.width(), geo.isEmpty() ? s.size().height() : geo.height());
    }

    int CaptureMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        Options o;

        if (const int r { ReadOptions(m, o, error) }; r < 0)
            return r;

        auto call { std::make_shared<Call>(m) };
        const auto done = [call](const Screenshot::Result &r) { call->reply(r); };

        // Screenshots: from the settings, then what's asked
        const auto screenshot = [&](Screenshot::Kind kind) {
            Screenshot::Request req { Screenshot::FromSettings(kind, o.clipboard.value_or(false)) };

            // Explicit files (or the clipboard) never show the thumbnail unless asked
            req.thumbnail = o.thumbnail.value_or(false);

            if (!o.files.empty() && !o.clipboard.value_or(false))
            {
                req.dest = Screenshot::Dest::File;
                req.files.assign(o.files.begin(), o.files.end());
                req.type.clear(); // Their extensions, unless a type is given
            }

            if (o.open.value_or(false) || !o.openWith.empty())
                req.dest = Screenshot::Dest::Open;

            req.openWith = o.openWith;

            if (!o.type.empty()) req.type = o.type;
            if (o.shadow) req.shadow = *o.shadow;
            if (o.cursor) req.cursor = *o.cursor;
            if (o.sound) req.sound = *o.sound;

            req.done = done;
            return req;
        };

        if (o.mode == "screen")
        {
            auto req { screenshot(Screenshot::Kind::Screens) };
            req.outputs = o.screens;
            Screenshot::Take(std::move(req));
        }
        else if (o.mode == "rect")
        {
            if (!o.rect || o.rect->isEmpty())
                return sd_bus_error_set(error, SD_BUS_ERROR_INVALID_ARGS, "rect is missing or empty");

            auto req { screenshot(Screenshot::Kind::Rect) };
            req.rect = *o.rect;
            Screenshot::Take(std::move(req));
        }
        else if (o.mode == "window")
        {
            ToplevelRole *window { FindWindow(o.window) };

            if (!window)
                return sd_bus_error_setf(error, ErrorFailed, "No window with id %s (see cz-screencapture -L)", o.window.c_str());

            auto req { screenshot(Screenshot::Kind::Window) };
            req.window.reset(window);
            req.cursor = false;
            Screenshot::Take(std::move(req));
        }
        else if (o.mode == "interactive" || o.mode == "toolbar")
        {
            CaptureUI::Options ui;
            ui.start = o.mode == "toolbar" ? CaptureUI::Options::Start::Toolbar :
                       o.start == "window" ? CaptureUI::Options::Start::Window : CaptureUI::Options::Start::Selection;
            ui.selectionOnly = o.selectionOnly;

            // The toolbar's starting mode (cz-screencapture -J), otherwise the last one used
            if (o.mode == "toolbar" && o.startSet)
            {
                if (o.start == "window") ui.toolbarMode = CaptureUI::Mode::Window;
                else if (o.start == "video") ui.toolbarMode = CaptureUI::Mode::RecordSelection;
                else if (o.start == "screen") ui.toolbarMode = CaptureUI::Mode::Screen;
                else ui.toolbarMode = CaptureUI::Mode::Selection;
            }

            ui.windowOnly = o.windowOnly;
            ui.clipboard = o.clipboard.value_or(false);

            // The toolbar from the settings (like ⇧⌘5), unless files are given
            if (o.mode == "interactive" || !o.files.empty() || o.clipboard || o.open || o.thumbnail)
                ui.request = screenshot(Screenshot::Kind::Rect);

            if (!o.files.empty())
                ui.recordingFile = o.files.front();

            ui.done = done;
            ui.cancelled = [call]{ call->reply({ .error = "cancelled" }); };
            CaptureUI::Begin(std::move(ui));
        }
        else if (o.mode == "video")
        {
            ScreenRecorder::Request req { ScreenRecorder::FromSettings() };

            if (!o.screens.empty())
                req.output = o.screens.front();

            if (o.rect)
            {
                req.rect = *o.rect;

                // The screen it's on
                if (req.output.empty())
                    for (auto *out : compositor()->outputs())
                        if (SkIRect::Intersects(out->rect(), *o.rect))
                        {
                            req.output = out->name();
                            break;
                        }
            }

            if (!o.files.empty())
                req.file = o.files.front();

            req.thumbnail = o.thumbnail.value_or(false);
            req.open = o.open.value_or(false) || !o.openWith.empty();
            req.openWith = o.openWith;
            req.maxSeconds = o.duration;

            if (o.audio) req.audio = *o.audio;
            if (o.clicks) req.clicks = *o.clicks;
            if (o.cursor) req.cursor = *o.cursor;

            req.done = done;
            ScreenRecorder::Start(std::move(req));
        }
        else
            return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "Unknown mode %s", o.mode.c_str());

        return 1; // Answered later
    }

    int StopRecordingMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        ScreenRecorder::Stop();
        return sd_bus_reply_method_return(m, "");
    }

    int IsRecordingMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        return sd_bus_reply_method_return(m, "b", int(ScreenRecorder::Active()));
    }

    int CancelMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        CaptureUI::Cancel();
        return sd_bus_reply_method_return(m, "");
    }

    int ListScreensMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        sd_bus_message *reply {};
        int r { sd_bus_message_new_method_return(m, &reply) };

        if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(s(iiii)d)");

        for (auto *o : compositor()->outputs())
        {
            if (r < 0)
                break;

            const SkIRect &rect { o->rect() };
            r = sd_bus_message_append(reply, "(s(iiii)d)", o->name().c_str(), rect.x(), rect.y(), rect.width(), rect.height(), double(o->scale()));
        }

        if (r >= 0) r = sd_bus_message_close_container(reply);
        if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);

        sd_bus_message_unref(reply);
        return r;
    }

    int ListWindowsMethod(sd_bus_message *m, void *, sd_bus_error *error)
    {
        if (!SameUser(m))
            return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

        sd_bus_message *reply {};
        int r { sd_bus_message_new_method_return(m, &reply) };

        if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(sss(iiii))");

        for (LSurface *s : compositor()->surfaces())
        {
            if (r < 0)
                break;

            if (!s->toplevel() || !s->mapped())
                continue;

            auto *t { static_cast<ToplevelRole*>(s->toplevel()) };
            const SkIRect rect { WindowRect(*t) };
            r = sd_bus_message_append(reply, "(sss(iiii))", t->foreignToplevelListIdentifier().c_str(), t->appId().c_str(),
                                      t->title().c_str(), rect.x(), rect.y(), rect.width(), rect.height());
        }

        if (r >= 0) r = sd_bus_message_close_container(reply);
        if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);

        sd_bus_message_unref(reply);
        return r;
    }

    const sd_bus_vtable VTable[]
    {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("Capture", "a{sv}", "as", CaptureMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("StopRecording", "", "", StopRecordingMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("IsRecording", "", "b", IsRecordingMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("Cancel", "", "", CancelMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("ListScreens", "", "a(s(iiii)d)", ListScreensMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("ListWindows", "", "a(sss(iiii))", ListWindowsMethod, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_SIGNAL("RecordingChanged", "b", 0),
        SD_BUS_VTABLE_END
    };
}

void CaptureBus::Init() noexcept
{
    sd_bus *bus { ShellBus::Bus() };

    if (!bus || s_object)
        return;

    if (const int r { sd_bus_add_object_vtable(bus, &s_object, Path, Interface, VTable, nullptr) }; r < 0)
        Log(CZWarning, CZLN, "Can't export {} on the session bus: {}", Interface, strerror(-r));

    sd_bus_flush(bus);
}

void CaptureBus::Clear() noexcept
{
    s_object = sd_bus_slot_unref(s_object);
}

void CaptureBus::EmitRecordingChanged(bool recording) noexcept
{
    sd_bus *bus { ShellBus::Bus() };

    if (!bus)
        return;

    sd_bus_emit_signal(bus, Path, Interface, "RecordingChanged", "b", int(recording));
    sd_bus_flush(bus);
}
