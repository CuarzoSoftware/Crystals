#include <Core/CaptureManager.h>
#include <Core/Client.h>
#include <Core/Crystals.h>
#include <Capture/CaptureRequest.h>
#include <Capture/ScreenRecorder.h>
#include <Core/Log.h>
#include <Roles/ToplevelRole.h>
#include <Louvre/Manager/LImageCaptureSession.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Roles/LLayerRole.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sys/stat.h>
#include <system_error>
#include <vector>

static constexpr const char *DockScope { "cz-shelf-dock" };

namespace
{
    // An executable: the file itself, whatever path the client's process sees it at
    struct Program
    {
        std::vector<std::filesystem::path> paths;
        std::vector<std::pair<dev_t, ino_t>> files {}; // Those there when Crystals started

        void find() noexcept
        {
            struct stat st;

            for (const auto &path : paths)
                if (stat(path.c_str(), &st) == 0)
                    files.emplace_back(st.st_dev, st.st_ino);
        }

        bool is(const struct stat &exe) const noexcept
        {
            // One updated since then keeps running from its old file
            for (const auto &[dev, ino] : files)
                if (exe.st_dev == dev && exe.st_ino == ino)
                    return true;

            struct stat st;

            for (const auto &path : paths)
                if (stat(path.c_str(), &st) == 0 && exe.st_dev == st.st_dev && exe.st_ino == st.st_ino)
                    return true;

            return false;
        }
    };

    Program s_shelf, s_portal;
}

static pid_t Pid(const LClient *client) noexcept
{
    pid_t pid { 0 };

    if (client)
        client->credentials(&pid);

    return pid;
}

static bool IsDockClient(LClient *client) noexcept
{
    if (!client)
        return false;

    for (LSurface *surface : GetCompositor()->surfaces())
        if (surface->client() == client && surface->layerRole() && surface->layerRole()->scope() == DockScope)
            return true;

    return false;
}

bool CaptureManager::IsThumbnail(const LImageCaptureSession &session) noexcept
{
    auto *manager { static_cast<CaptureManager*>(imageCaptureManager()) };
    return manager && manager->m_thumbnails.contains(&session);
}

SkISize CaptureManager::ThumbnailSize(LToplevelRole &toplevel) noexcept
{
    auto &tl { static_cast<ToplevelRole&>(toplevel) };
    SkISize size { tl.windowGeometry().size() };

    if (size.isEmpty())
        size = tl.surface()->size();

    size.fHeight += tl.titlebarHeight();

    if (size.isEmpty())
        return { 1, 1 };

    // Fit within ThumbnailMaxSide (never larger than the window at its scale)
    const Float32 maxScale { Float32(std::max(1, tl.surface()->scale())) };
    const Float32 s { std::min(maxScale, Float32(ThumbnailMaxSide) / Float32(std::max(size.width(), size.height()))) };
    return { std::max(1, Int32(std::lround(size.width() * s))), std::max(1, Int32(std::lround(size.height() * s))) };
}

void CaptureManager::sessionRequest(LImageCaptureSession *session)
{
    if (session->sourceType() == LImageCaptureSourceType::ForeignToplevel && !session->isCursorSession() &&
        session->toplevel() && IsDockClient(session->client()) && IsTrusted(*session))
    {
        m_thumbnails.insert(session);
        session->setBufferSize(ThumbnailSize(*session->toplevel()));
    }

    Client *client { static_cast<Client*>(session->client()) };

    if (IsTrusted(*session) || (client && client->capturePermission.covers(session->toplevel())))
        session->accept();
    else if (client && client->capturePermission.denials >= 2)
        session->stop();
    else
        CaptureRequest::Sync();
}

void CaptureManager::Init() noexcept
{
    s_shelf = { { std::filesystem::path(CRYSTALS_BINDIR) / "cz-shelf" } };
    s_portal = { { std::filesystem::path(CRYSTALS_LIBEXECDIR) / "xdg-desktop-portal-cz" } };

    // Or installed next to Crystals, in another prefix
    std::error_code ec;

    if (const auto exe { std::filesystem::read_symlink("/proc/self/exe", ec) }; !ec)
    {
        s_shelf.paths.push_back(exe.parent_path() / "cz-shelf");
        s_portal.paths.push_back(exe.parent_path().parent_path() / "libexec" / "xdg-desktop-portal-cz");
    }

    s_shelf.find();
    s_portal.find();
}

bool CaptureManager::IsTrusted(const LImageCaptureSession &session) noexcept
{
    const pid_t pid { Pid(session.client()) };

    if (pid <= 0)
        return false;

    // Not any cz-screenrecord: another app could run it
    if (ScreenRecorder::IsRecorder(pid))
        return true;

    // Through the link: the file it runs, even if it was replaced or is in a sandbox
    struct stat exe;

    if (stat(("/proc/" + std::to_string(pid) + "/exe").c_str(), &exe) != 0)
        return false;

    return s_portal.is(exe) || (session.toplevel() && s_shelf.is(exe));
}

std::string CaptureManager::ProgramName(LClient *client) noexcept
{
    const pid_t pid { Pid(client) };

    if (pid <= 0)
        return {};

    std::error_code ec;
    std::string name { std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec).filename().string() };

    if (ec)
        return {};

    if (constexpr std::string_view deleted { " (deleted)" }; name.ends_with(deleted))
        name.resize(name.size() - deleted.size());

    // A file can have any name
    std::replace_if(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; }, ' ');
    return name;
}

LImageCaptureSession *CaptureManager::FirstPending() noexcept
{
    if (auto *manager { imageCaptureManager() })
        for (auto *session : manager->sessions())
            if (session->state() == LImageCaptureSession::Pending)
                return session;

    return nullptr;
}

void CaptureManager::Answer(LImageCaptureSession &session, bool allow) noexcept
{
    auto *client { static_cast<Client*>(session.client()) };
    LToplevelRole *window { session.toplevel() };

    Log(CZInfo, CZLN, "Capture of {} by {} (pid {}) {}", window ? "a window" : "the screen", ProgramName(client), Pid(client), allow ? "allowed" : "not allowed");

    if (!client)
    {
        if (allow)
            session.accept();
        else
            session.stop();

        return;
    }

    auto &permission { client->capturePermission };

    if (!allow)
        permission.denials++;
    else if (window)
        permission.windows.emplace_back(window);
    else
        permission.screens = true;

    // A copy: answering may change them
    const auto sessions { imageCaptureManager()->sessions() };

    for (auto *other : sessions)
    {
        if (other->client() != client || other->state() != LImageCaptureSession::Pending)
            continue;

        if (!allow)
            other->stop();
        else if (permission.covers(other->toplevel()))
            other->accept();
    }
}

void CaptureManager::sessionDestroyed(LImageCaptureSession *session)
{
    m_thumbnails.erase(session);
    CaptureRequest::Forget(session);
}

void CaptureManager::ToplevelChanged(LToplevelRole &toplevel) noexcept
{
    auto *manager { imageCaptureManager() };

    if (!manager)
        return;

    // A copy: capturing may change the sessions
    const auto sessions { manager->sessions() };

    for (auto *session : sessions)
        if (session->toplevel() == &toplevel && !session->isCursorSession() && session->state() == LImageCaptureSession::Accepted)
            session->addDamage(SkRegion(SkIRect::MakeSize(session->bufferSize())));
}
