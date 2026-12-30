#include <Louvre/LCompositor.h>
#include <Core/ShellBus.h>
#include <Core/ShellServices.h>
#include <Core/Attention.h>
#include <Core/Workspaces.h>
#include <Core/Crystals.h>
#include <Core/Client.h>
#include <Core/Log.h>
#include <Core/SoundSettings.h>
#include <Core/Tabs.h>
#include <algorithm>
#include <chrono>
#include <Effects/OpenFromIcon.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Seat/LOutput.h>
#include <CZ/Louvre/LLauncher.h>
#include <unistd.h>
#include <Core/CZBus.h>
#include <systemd/sd-bus.h>
#include <map>
#include <memory>
#include <unordered_map>
#include <cstring>

static constexpr const char *DeskAppId { "org.cuarzo.Desk" }; // Its windows'

static std::shared_ptr<CZBus> s_bus; // Kept: the connection closes with its last reference
static sd_bus_slot *s_launchedMatch {};
static sd_bus_slot *s_startedMatch {};
static sd_bus_slot *s_deskLaunchedMatch {};
static sd_bus_slot *s_launchpadLaunchedMatch {};
static sd_bus_slot *s_groupRectMatch {};
static sd_bus_slot *s_object {};
static sd_bus_slot *s_nameOwnerMatch {};
static std::unordered_map<std::string, std::string> s_nameOwners; // Well-known name → unique name

// Only Desk may announce its windows
static bool SentByDesk(sd_bus_message *m) noexcept
{
    Client *desk { GetCompositor()->deskClient() };

    if (!desk)
        return false;

    pid_t deskPid { 0 };
    desk->credentials(&deskPid);

    sd_bus_creds *creds { nullptr };
    pid_t pid { 0 };
    const bool ok { sd_bus_query_sender_creds(m, SD_BUS_CREDS_PID, &creds) >= 0 && sd_bus_creds_get_pid(creds, &pid) >= 0 };
    sd_bus_creds_unref(creds);
    return ok && pid > 0 && pid == deskPid;
}

static int OpenFromIconMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    const char *title {};
    Int32 x, y, w, h;

    if (const int r { sd_bus_message_read(m, "siiii", &title, &x, &y, &w, &h) }; r < 0)
        return r;

    if (!SentByDesk(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Only Desk can announce windows");

    OpenFromIcon::Expect(title ? title : "", SkRect::MakeXYWH(x, y, w, h));
    return sd_bus_reply_method_return(m, "");
}

// Only the user's own processes (the session bus is theirs, but just in case)
static bool SentByUser(sd_bus_message *m) noexcept
{
    sd_bus_creds *creds { nullptr };
    uid_t uid { 0 };
    const bool ok { sd_bus_query_sender_creds(m, SD_BUS_CREDS_EUID, &creds) >= 0 && sd_bus_creds_get_euid(creds, &uid) >= 0 };
    sd_bus_creds_unref(creds);
    return ok && uid == geteuid();
}

static int AppProcessMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    const char *appId {};

    if (const int r { sd_bus_message_read(m, "s", &appId) }; r < 0)
        return r;

    if (!SentByUser(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

    UInt32 pid { 0 };

    for (LSurface *s : GetCompositor()->surfaces())
        if (s->toplevel() && s->toplevel()->appId() == (appId ? appId : "") &&
            GetCompositor()->appClient(s->toplevel()) == s->client()) // Not a dialog shown for it by another process
            if ((pid = UInt32(static_cast<Client*>(s->client())->appPid())) != 0)
                break;

    return sd_bus_reply_method_return(m, "u", pid);
}

static int AppsMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    if (!SentByUser(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

    std::map<std::pair<std::string, UInt32>, Client*> apps;

    if (Client *desk { GetCompositor()->deskClient() })
        if (const pid_t pid { desk->appPid() }; pid > 0)
            apps[{ DeskAppId, UInt32(pid) }] = desk;

    for (LSurface *s : GetCompositor()->surfaces())
    {
        // Nor dialogs shown for an app by another process (e.g. the portal's file chooser)
        if (!s->toplevel() || !s->mapped() || (s->parent() && s->parent()->client() != s->client()) ||
            GetCompositor()->appClient(s->toplevel()) != s->client() || Crystals::IsShellClient(s->client()))
            continue;

        auto *client { static_cast<Client*>(s->client()) };

        if (const pid_t pid { client->appPid() }; pid > 0)
            apps[{ s->toplevel()->appId(), UInt32(pid) }] = client;
    }

    sd_bus_message *reply { nullptr };
    int r { sd_bus_message_new_method_return(m, &reply) };

    if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(sub)");

    for (const auto &[app, client] : apps)
    {
        const int responding { client->checkResponding() };

        if (r >= 0) r = sd_bus_message_open_container(reply, 'r', "sub");

        // Refused if it isn't valid UTF-8 (a client may set anything)
        if (r >= 0 && (r = sd_bus_message_append_basic(reply, 's', app.first.c_str())) == -EINVAL)
            r = sd_bus_message_append_basic(reply, 's', "");

        if (r >= 0) r = sd_bus_message_append(reply, "ub", app.second, responding);
        if (r >= 0) r = sd_bus_message_close_container(reply);
    }

    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);

    sd_bus_message_unref(reply);
    return r < 0 ? r : 1;
}

static int PlayInterfaceSoundMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    const char *name {};

    if (const int r { sd_bus_message_read(m, "s", &name) }; r < 0)
        return r;

    // A sound theme name only (e.g. "mail-sent"), never a path
    const std::string sound { name ? name : "" };

    if (sound.empty() || sound.size() > 64 ||
        !std::all_of(sound.begin(), sound.end(), [](char c){ return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }))
        return sd_bus_error_set(error, SD_BUS_ERROR_INVALID_ARGS, "Not a sound name");

    if (!SentByUser(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

    // The same one at most a few times per second (e.g. many items dropped at once)
    static std::unordered_map<std::string, std::chrono::steady_clock::time_point> last;
    const auto now { std::chrono::steady_clock::now() };

    if (auto it { last.find(sound) }; it == last.end() || now - it->second > std::chrono::milliseconds(150))
    {
        last[sound] = now;
        SoundSettings::PlayInterfaceSound(sound);
    }

    return sd_bus_reply_method_return(m, "");
}

static int RestoreTabGroupMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    UInt32 id;
    Int32 window;

    if (const int r { sd_bus_message_read(m, "ui", &id, &window) }; r < 0)
        return r;

    if (!SentByUser(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

    Tabs::RestoreById(id, window);
    return sd_bus_reply_method_return(m, "");
}

static int CloseTabGroupMethod(sd_bus_message *m, void *, sd_bus_error *error)
{
    UInt32 id;

    if (const int r { sd_bus_message_read(m, "u", &id) }; r < 0)
        return r;

    if (!SentByUser(m))
        return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "Not the session's user");

    Tabs::CloseById(id);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable CrystalsVTable[]
{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("OpenFromIcon", "siiii", "", OpenFromIconMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AppProcess", "s", "u", AppProcessMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Apps", "", "a(sub)", AppsMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayInterfaceSound", "s", "", PlayInterfaceSoundMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RestoreTabGroup", "ui", "", RestoreTabGroupMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseTabGroup", "u", "", CloseTabGroupMethod, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

void ShellBus::Init() noexcept
{
    if (s_bus)
        return;

    s_bus = CZBus::GetOrMakeUser();

    if (!s_bus)
        return;

    sd_bus_match_signal_async(s_bus->bus(), &s_launchedMatch, nullptr, "/org/cuarzo/Shelf",
        "org.cuarzo.Shelf", "AppLaunched",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            const char *appId {};

            if (sd_bus_message_read(m, "s", &appId) >= 0 && appId)
            {
                Attention::UserLaunched(appId);
                HideLaunchpad();
            }

            return 0;
        }, nullptr, nullptr);

    // Apps (or files with their apps) opened from Desk: the same
    sd_bus_match_signal_async(s_bus->bus(), &s_deskLaunchedMatch, nullptr, "/org/cuarzo/Desk",
        "org.cuarzo.Desk", "AppLaunched",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            const char *appId {};

            if (SentByDesk(m) && sd_bus_message_read(m, "s", &appId) >= 0 && appId)
            {
                Attention::UserLaunched(appId);
                HideLaunchpad();
            }

            return 0;
        }, nullptr, nullptr);

    // Apps opened from Launchpad: the same
    sd_bus_match_signal_async(s_bus->bus(), &s_launchpadLaunchedMatch, nullptr, "/org/cuarzo/Launchpad",
        "org.cuarzo.Launchpad", "AppLaunched",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            const char *appId {};

            if (sd_bus_message_read(m, "s", &appId) >= 0 && appId)
                Attention::UserLaunched(appId);

            return 0;
        }, nullptr, nullptr);

    // Who owns each well-known name: apps own their app id (see Crystals::appClient())
    sd_bus_match_signal_async(s_bus->bus(), &s_nameOwnerMatch, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "NameOwnerChanged",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            const char *name {}, *oldOwner {}, *newOwner {};

            if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) < 0 || !name || name[0] == ':')
                return 0;

            if (!newOwner || !newOwner[0])
            {
                s_nameOwners.erase(name);
                return 0;
            }

            s_nameOwners[name] = newOwner;
            GetCompositor()->appIdOwned(name);
            return 0;
        }, nullptr, nullptr);

    sd_bus_match_signal_async(s_bus->bus(), &s_startedMatch, nullptr, "/org/cuarzo/Shelf",
        "org.cuarzo.Shelf", "Started",
        [](sd_bus_message *, void *, sd_bus_error *) -> int {
            Workspaces::NotifyFullscreenAll();
            Tabs::AnnounceMinimized();
            return 0;
        }, nullptr, nullptr);

    sd_bus_match_signal_async(s_bus->bus(), &s_groupRectMatch, nullptr, "/org/cuarzo/Shelf",
        "org.cuarzo.Shelf", "TabGroupRect",
        [](sd_bus_message *m, void *, sd_bus_error *) -> int {
            UInt32 id;
            Int32 x, y, w, h;

            if (sd_bus_message_read(m, "uiiii", &id, &x, &y, &w, &h) >= 0)
                Tabs::SetDockRect(id, SkIRect::MakeXYWH(x, y, w, h));

            return 0;
        }, nullptr, nullptr);

    // Desk's and Shelf's calls (see OpenFromIcon, AppProcess)
    int r { sd_bus_add_object_vtable(s_bus->bus(), &s_object, "/org/cuarzo/Crystals", "org.cuarzo.Crystals", CrystalsVTable, nullptr) };

    if (r >= 0)
        r = sd_bus_request_name(s_bus->bus(), "org.cuarzo.Crystals", 0);

    if (r < 0)
        Log(CZWarning, CZLN, "Can't own org.cuarzo.Crystals on the session bus: {}", strerror(-r));

    sd_bus_flush(s_bus->bus());
}

sd_bus *ShellBus::Bus() noexcept
{
    return s_bus ? s_bus->bus() : nullptr;
}

const std::string &ShellBus::NameOwner(const std::string &name) noexcept
{
    static const std::string none;
    const auto it { s_nameOwners.find(name) };
    return it == s_nameOwners.end() ? none : it->second;
}

std::vector<std::string> ShellBus::NamesOwnedBy(const std::string &uniqueName) noexcept
{
    std::vector<std::string> names;

    for (const auto &[name, owner] : s_nameOwners)
        if (owner == uniqueName)
            names.emplace_back(name);

    return names;
}

void ShellBus::Clear() noexcept
{
    s_object = sd_bus_slot_unref(s_object);
    s_launchedMatch = sd_bus_slot_unref(s_launchedMatch);
    s_groupRectMatch = sd_bus_slot_unref(s_groupRectMatch);
    s_startedMatch = sd_bus_slot_unref(s_startedMatch);
    s_deskLaunchedMatch = sd_bus_slot_unref(s_deskLaunchedMatch);
    s_launchpadLaunchedMatch = sd_bus_slot_unref(s_launchpadLaunchedMatch);
    s_nameOwnerMatch = sd_bus_slot_unref(s_nameOwnerMatch);
    s_nameOwners.clear();
    s_bus.reset();
}

void ShellBus::HideLaunchpad() noexcept
{
    for (LSurface *surface : compositor()->surfaces())
        if (surface->mapped() && !surface->parent() && Crystals::IsLaunchpad(surface))
        {
            Launchpad(LaunchpadAction::Hide);
            return;
        }
}

void ShellBus::Launchpad(LaunchpadAction action) noexcept
{
    const bool hide { action == LaunchpadAction::Hide };

    // Not running (e.g. it crashed): started, which shows it
    const auto start { [hide]{
        if (!hide)
            ShellServices::StartLaunchpad();
    }};

    if (!s_bus)
    {
        start();
        return;
    }

    const std::string output { cursor() && cursor()->output() ? cursor()->output()->name() : std::string() };
    sd_bus_message *call {};
    int r { sd_bus_message_new_method_call(s_bus->bus(), &call, "org.cuarzo.Launchpad", "/org/cuarzo/Launchpad", "org.cuarzo.Launchpad",
                                           hide ? "Hide" : action == LaunchpadAction::Show ? "Show" : "Toggle") };

    if (r >= 0)
        r = sd_bus_message_set_auto_start(call, false);

    if (r >= 0 && !hide)
        r = sd_bus_message_append(call, "s", output.c_str());

    // No owner: the reply is an error
    if (r >= 0)
        r = sd_bus_call_async(s_bus->bus(), nullptr, call,
            [](sd_bus_message *reply, void *userdata, sd_bus_error *) -> int {
                if (sd_bus_message_is_method_error(reply, nullptr) && userdata)
                    ShellServices::StartLaunchpad();

                return 0;
            }, hide ? nullptr : (void*)1, 2000000);

    sd_bus_message_unref(call);

    if (r < 0)
        start();
    else
        sd_bus_flush(s_bus->bus());
}

void ShellBus::ShowForceQuit() noexcept
{
    if (!s_bus)
        return;

    sd_bus_message *call {};
    int r { sd_bus_message_new_method_call(s_bus->bus(), &call, "org.cuarzo.Firmament", "/org/cuarzo/Firmament", "org.cuarzo.Firmament", "ShowForceQuit") };

    if (r >= 0) r = sd_bus_message_set_auto_start(call, false);
    if (r >= 0) r = sd_bus_message_set_expect_reply(call, false);
    if (r >= 0) r = sd_bus_send(s_bus->bus(), call, nullptr);

    sd_bus_message_unref(call);

    if (r < 0)
        Log(CZWarning, CZLN, "Can't show the Force Quit window: {}", strerror(-r));
    else
        sd_bus_flush(s_bus->bus());
}

void ShellBus::EmitAppAttention(const std::string &appId) noexcept
{
    if (!s_bus || appId.empty())
        return;

    sd_bus_emit_signal(s_bus->bus(), "/org/cuarzo/Crystals", "org.cuarzo.Crystals", "AppAttention", "s", appId.c_str());
    sd_bus_flush(s_bus->bus());
}

void ShellBus::EmitFullscreenChanged(bool fullscreen, const std::string &output) noexcept
{
    if (!s_bus)
        return;

    sd_bus_emit_signal(s_bus->bus(), "/org/cuarzo/Crystals", "org.cuarzo.Crystals", "FullscreenChanged", "bs", int(fullscreen), output.c_str());
    sd_bus_flush(s_bus->bus());
}

void ShellBus::EmitWorkspaceChanged(const std::string &output, UInt32 index) noexcept
{
    if (!s_bus)
        return;

    sd_bus_emit_signal(s_bus->bus(), "/org/cuarzo/Crystals", "org.cuarzo.Crystals", "WorkspaceChanged", "su", output.c_str(), index);
    sd_bus_flush(s_bus->bus());
}

void ShellBus::EmitTabGroupMinimized(UInt32 id, const std::vector<TabWindow> &windows, UInt32 shown) noexcept
{
    if (!s_bus)
        return;

    sd_bus_message *m { nullptr };
    int r { sd_bus_message_new_signal(s_bus->bus(), &m, "/org/cuarzo/Crystals", "org.cuarzo.Crystals", "TabGroupMinimized") };

    if (r >= 0) r = sd_bus_message_append(m, "u", id);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(ss)");

    for (const TabWindow &window : windows)
    {
        if (r >= 0) r = sd_bus_message_open_container(m, 'r', "ss");

        // Refused if it isn't valid UTF-8 (a client may set anything)
        for (const std::string *text : { &window.appId, &window.title })
            if (r >= 0 && (r = sd_bus_message_append_basic(m, 's', text->c_str())) == -EINVAL)
                r = sd_bus_message_append_basic(m, 's', "");

        if (r >= 0) r = sd_bus_message_close_container(m);
    }

    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_append(m, "u", shown);
    if (r >= 0) r = sd_bus_send(s_bus->bus(), m, nullptr);

    if (r < 0)
        Log(CZWarning, CZLN, "Can't tell the dock about a group of tabs: {}", strerror(-r));

    sd_bus_message_unref(m);
    sd_bus_flush(s_bus->bus());
}
