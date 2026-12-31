#include <Capture/ScreenRecorder.h>
#include <Capture/CaptureBus.h>
#include <Capture/CaptureSettings.h>
#include <Capture/CaptureUI.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/MainQueue.h>
#include <Core/Log.h>
#include <Core/CZTimer.h>
#include <Core/CZEventSource.h>
#include <Scene/Scene.h>
#include <Seat/Output.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Cursor/LCursor.h>
#include <Ream/RImage.h>
#include <Ream/RMatrixUtils.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkImage.h>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <format>
#include <list>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
    constexpr SkScalar ClickRadius { 20.f };
    constexpr Int64 ClickMs { 450 };

    // A click shown on screen (and so in the movie): a circle growing a bit while it fades out
    struct Click
    {
        Click(SkPoint pos) noexcept :
            time(Clock::now()), pos(pos),
            circle(SkColorSetA(SK_ColorBLACK, 90), CZBorderRadius::Make(ClickRadius), &GetScene()->top)
        {
            circle.setPassive();
            circle.layout().setPositionType(YGPositionTypeAbsolute);
            update(0.f);
        }

        void update(SkScalar t) noexcept
        {
            const SkScalar r { ClickRadius * (0.7f + 0.3f * t) };
            circle.setBorderRadius(CZBorderRadius::Make(r));
            circle.layout().setPosition(YGEdgeLeft, pos.x() - r);
            circle.layout().setPosition(YGEdgeTop, pos.y() - r);
            circle.layout().setWidth(2.f * r);
            circle.layout().setHeight(2.f * r);
            circle.setOpacity(1.f - t);
        }

        Clock::time_point time;
        SkPoint pos;
        AKRoundSolidColor circle;
    };

    struct Recording
    {
        ScreenRecorder::Request req;
        Output *output { nullptr };
        SkIRect region {};
        fs::path path;
        pid_t pid { -1 };
        std::shared_ptr<CZEventSource> exitSource; // Its pidfd
        bool stopping { false };
        SkBitmap first;                            // For the thumbnail (see Capture())
        bool firstRead { false };
    };

    std::shared_ptr<Recording> s_rec;
    std::list<Click> s_clicks;
    CZTimer *s_clickTimer { nullptr }; // Never destroyed: no timer outlives the event loop at exit

    SkBitmap Shrink(const SkBitmap &src, Int32 maxSide) noexcept
    {
        const SkScalar k { std::min(1.f, SkScalar(maxSide) / SkScalar(std::max(src.width(), src.height()))) };
        SkBitmap dst;

        if (!dst.tryAllocPixels(SkImageInfo::MakeN32Premul(std::max(1, SkScalarRoundToInt(src.width() * k)), std::max(1, SkScalarRoundToInt(src.height() * k)))))
            return {};

        SkCanvas c { dst };
        c.drawImageRect(src.asImage(), SkRect::Make(dst.dimensions()), SkSamplingOptions(SkCubicResampler::Mitchell()));
        return dst;
    }

    // Starts cz-screenrecord (its own process group: Ctrl+C in a terminal that started the
    // compositor never reaches it). Its output goes to the compositor's log.
    pid_t Spawn(const std::vector<std::string> &args) noexcept
    {
        std::vector<char*> argv;

        for (const auto &a : args)
            argv.push_back(const_cast<char*>(a.c_str()));

        argv.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&actions, STDERR_FILENO, STDOUT_FILENO);

        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        posix_spawnattr_setpgroup(&attr, 0);
        sigset_t none, defaults;
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&attr, &none);
        sigemptyset(&defaults);
        sigaddset(&defaults, SIGINT);
        sigaddset(&defaults, SIGTERM);
        sigaddset(&defaults, SIGPIPE);
        posix_spawnattr_setsigdefault(&attr, &defaults);

        // Our display (the compositor's own environment may name another one, e.g. nested)
        std::vector<std::string> env;
        std::vector<char*> envp;
        const char *display { getenv("CZ_LOUVRE_WAYLAND_DISPLAY") };

        for (char **e = environ; *e; e++)
            if (!display || !std::string_view(*e).starts_with("WAYLAND_DISPLAY="))
                env.emplace_back(*e);

        if (display)
            env.push_back(std::string("WAYLAND_DISPLAY=") + display);

        for (auto &e : env)
            envp.push_back(e.data());

        envp.push_back(nullptr);

        pid_t pid { -1 };
        const int r { posix_spawnp(&pid, argv[0], &actions, &attr, argv.data(), envp.data()) };
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attr);
        return r == 0 ? pid : -1;
    }

    void Finished(std::shared_ptr<Recording> rec, bool ok, const std::string &error) noexcept
    {
        Screenshot::Result result;

        if (!ok)
        {
            std::error_code ec;
            fs::remove(rec->path, ec);
            result.error = error;
            Log(CZError, CZLN, "Screen recording failed: {}", error);

            if (rec->req.done)
                rec->req.done(result);

            return;
        }

        result.ok = true;
        result.paths = { rec->path.string() };
        Log(CZInfo, CZLN, "Screen recording saved to {}", rec->path.string());

        if (rec->req.thumbnail && !rec->first.empty())
        {
            FloatingThumbnail::Item item;
            item.preview = Shrink(rec->first, 480);
            item.path = rec->path;
            item.video = true;
            item.open = rec->req.open;
            item.openWith = rec->req.openWith;
            item.done = [done = rec->req.done, result](bool kept) {
                if (!done)
                    return;

                Screenshot::Result r { result };

                if (!kept)
                {
                    r.ok = false;
                    r.error = "deleted";
                }

                done(r);
            };
            FloatingThumbnail::Show(std::move(item));
            return;
        }

        if (rec->req.open)
            Screenshot::Open(rec->path.string(), rec->req.openWith);

        if (rec->req.done)
            rec->req.done(result);
    }

    // The recorder exited: reaped, the movie is saved (or not)
    void Exited(std::shared_ptr<Recording> rec) noexcept
    {
        rec->exitSource.reset();
        int status { 0 };

        while (waitpid(rec->pid, &status, 0) < 0 && errno == EINTR) {}

        rec->pid = -1;

        // Exited by itself (its duration, an error, the output gone)
        if (s_rec == rec)
            ScreenRecorder::Stop();

        const bool ok { WIFEXITED(status) && WEXITSTATUS(status) == 0 };
        std::string error;

        if (!ok)
            error = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? "cz-screenrecord isn't installed" :
                    "cz-screenrecord failed (see the compositor's log)";

        Finished(rec, ok, error);
    }

    void UpdateClicks() noexcept
    {
        const auto now { Clock::now() };

        while (!s_clicks.empty() && now - s_clicks.front().time > std::chrono::milliseconds(ClickMs))
            s_clicks.pop_front();

        for (auto &click : s_clicks)
            click.update(std::chrono::duration<SkScalar, std::milli>(now - click.time).count() / SkScalar(ClickMs));

        for (auto *o : compositor()->outputs())
            o->repaint();

        if (s_clicks.empty())
            s_clickTimer->stop();
    }
}

ScreenRecorder::Request ScreenRecorder::FromSettings() noexcept
{
    const CaptureSettings s { CaptureSettings::Load() };
    Request req;
    req.audio = s.audio;
    req.fps = s.frameRate;
    req.clicks = s.showClicks;
    req.thumbnail = s.showThumbnail;
    req.open = s.target == CaptureSettings::Target::Preview;
    return req;
}

bool ScreenRecorder::Start(Request req) noexcept
{
    const auto fail = [&req](const std::string &error) {
        Log(CZError, CZLN, "Screen recording not started: {}", error);

        if (req.done)
            req.done({ .error = error });

        return false;
    };

    if (s_rec)
        return fail("already recording");

    Output *output { nullptr };

    for (auto *o : compositor()->outputs())
        if (req.output.empty() ? o == cursor()->output() : o->name() == req.output)
            output = static_cast<Output*>(o);

    if (!output || !output->image())
        return fail("no such screen");

    SkIRect region { output->rect() };

    if (!req.rect.isEmpty() && !region.intersect(req.rect))
        return fail("the portion isn't on that screen");

    auto rec { std::make_shared<Recording>() };
    rec->output = output;
    rec->region = region;

    // Where
    if (!req.file.empty())
        rec->path = req.file;
    else
    {
        const fs::path dir { CaptureSettings::Load().locationDir() };

        if (dir.empty())
            return fail("HOME isn't set");

        std::error_code ec;
        fs::create_directories(dir, ec);
        rec->path = Screenshot::FreePath(dir, Screenshot::BaseName("Screen Recording"), "mov");
    }

    if (rec->path.has_parent_path())
    {
        std::error_code ec;
        fs::create_directories(rec->path.parent_path(), ec);
    }

    // The portion, in the output's buffer pixels
    const SkISize size { output->image()->size() };
    const SkMatrix toBuffer { RMatrixUtils::VirtualToImage(output->transform(), SkRect::Make(output->rect()), SkRect::Make(size)) };
    SkIRect crop { toBuffer.mapRect(SkRect::Make(region)).round() };

    if (!crop.intersect(SkIRect::MakeSize(size)))
        return fail("the portion isn't on that screen");

    std::vector<std::string> args { "cz-screenrecord", "--output", output->name(),
        "--crop", std::format("{},{},{},{}", crop.x(), crop.y(), crop.width(), crop.height()) };

    args.push_back("--fps");
    args.push_back(std::to_string(std::max(0, req.fps)));

    if (req.audio)
        args.push_back("--audio");

    if (!req.cursor)
        args.push_back("--no-cursor");

    if (req.maxSeconds > 0)
    {
        args.push_back("--seconds");
        args.push_back(std::to_string(req.maxSeconds));
    }

    args.push_back(rec->path.string());
    rec->req = std::move(req);
    rec->pid = Spawn(args);

    if (rec->pid < 0)
        return fail("cz-screenrecord isn't installed");

    // Reaped from the main loop once it exits
    const int pidfd { int(syscall(SYS_pidfd_open, rec->pid, 0)) };

    if (pidfd >= 0)
        rec->exitSource = CZEventSource::Make(pidfd, EPOLLIN, CZOwn::Own, [rec](int, UInt32, CZEventSource*) {
            Exited(rec);
        });

    if (!rec->exitSource)
    {
        if (pidfd >= 0)
            close(pidfd);

        kill(rec->pid, SIGKILL);
        waitpid(rec->pid, nullptr, 0);
        return fail("can't watch cz-screenrecord");
    }

    s_rec = rec;
    Log(CZInfo, CZLN, "Screen recording started ({} {}x{} at {},{}, buffer pixels {},{} {}x{})", output->name(),
        region.width(), region.height(), region.x(), region.y(), crop.x(), crop.y(), crop.width(), crop.height());
    output->repaint(); // The first frame, for the thumbnail (see Capture())
    CaptureBus::EmitRecordingChanged(true);
    CaptureUI::RecordingChanged();
    return true;
}

void ScreenRecorder::Stop() noexcept
{
    if (!s_rec)
        return;

    auto rec { std::move(s_rec) };

    // It finishes the movie, then exits (see Exited())
    if (rec->pid > 0 && !rec->stopping)
    {
        rec->stopping = true;
        kill(rec->pid, SIGINT);
    }

    Log(CZInfo, CZLN, "Screen recording stopped, saving {}", rec->path.string());
    CaptureBus::EmitRecordingChanged(false);
    CaptureUI::RecordingChanged();
}

bool ScreenRecorder::IsRecorder(pid_t pid) noexcept
{
    return s_rec && s_rec->pid > 0 && s_rec->pid == pid;
}

bool ScreenRecorder::Active() noexcept
{
    return s_rec != nullptr;
}

void ScreenRecorder::PointerButton(bool pressed) noexcept
{
    if (!s_rec || !pressed || !s_rec->req.clicks)
        return;

    if (!s_clickTimer)
        s_clickTimer = new CZTimer();

    s_clicks.emplace_back(cursor()->pos());

    if (!s_clickTimer->running())
    {
        s_clickTimer->setCallback([](CZTimer *timer) {
            UpdateClicks();

            if (!s_clicks.empty())
                timer->start(16);
        });
        s_clickTimer->start(16);
    }

    UpdateClicks();
}

bool ScreenRecorder::Pending(Output &output) noexcept
{
    return s_rec && s_rec->output == &output;
}

void ScreenRecorder::OutputRemoved(Output &output) noexcept
{
    // The recorder's session stops too: it saves the movie and exits
    if (s_rec && s_rec->output == &output)
        s_rec->output = nullptr;
}

void ScreenRecorder::Capture(Output &output) noexcept
{
    // The first frame, once, for the thumbnail (the recorder reads the rest itself)
    if (!s_rec || s_rec->output != &output || s_rec->firstRead || !s_rec->req.thumbnail)
        return;

    s_rec->firstRead = true;
    SkScalar scale { 1 };

    if (!Screenshot::ReadFrame(output, s_rec->region, s_rec->first, scale))
        s_rec->first.reset();
}

void ScreenRecorder::Clear() noexcept
{
    s_clicks.clear();

    if (!s_rec)
        return;

    auto rec { s_rec };
    rec->req.thumbnail = false;
    Stop();

    // Saved before leaving
    if (rec->pid > 0)
    {
        int status { 0 };
        while (waitpid(rec->pid, &status, 0) < 0 && errno == EINTR) {}
        rec->pid = -1;
        rec->exitSource.reset();
    }
}
