#include <Capture/ScreenRecorder.h>
#include <Capture/CaptureBus.h>
#include <Capture/CaptureSettings.h>
#include <Capture/CaptureUI.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/MainQueue.h>
#include <Core/Log.h>
#include <Core/CZTimer.h>
#include <Seat/Output.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Cursor/LCursorSource.h>
#include <Ream/RImage.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkImage.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <fcntl.h>
#include <format>
#include <mutex>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char **environ;

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
    constexpr int FrameRate { 30 };
    constexpr SkScalar ClickRadius { 20.f };
    constexpr Int64 ClickMs { 450 };

    struct Click
    {
        Clock::time_point time;
        SkPoint pos;
    };

    // Shared by the main thread, the output's paint thread (under the compositor's lock) and the
    // writer thread
    struct Recording
    {
        ScreenRecorder::Request req;
        Output *output { nullptr };
        SkIRect region {};
        fs::path path;
        bool cursorPlaneWasEnabled { false };

        // Paint thread
        SkISize frameSize {};
        std::shared_ptr<const RImage> cursorImage; // Its pixels, read once per image
        SkBitmap cursorBitmap;
        std::deque<Click> clicks;
        bool sizeChanged { false };

        // Writer
        std::mutex mutex;
        std::condition_variable cv;
        std::shared_ptr<SkBitmap> latest;  // Composited, the last one read
        bool fresh { false };              // Not written yet
        bool stop { false };
        SkBitmap first;                    // For the thumbnail
        std::thread writer;
        std::string error;
    };

    std::shared_ptr<Recording> s_rec;
    CZTimer *s_maxTimer { nullptr };

    // The first H.264 encoder ffmpeg has (libx264 may be missing: Fedora's ffmpeg-free has it as a
    // plugin), checked once
    std::vector<std::string> EncoderArgs() noexcept
    {
        static std::once_flag once;
        static std::vector<std::string> args;

        std::call_once(once, []{
            std::string out;
            int fds[2];

            if (pipe2(fds, O_CLOEXEC) == 0)
            {
                posix_spawn_file_actions_t actions;
                posix_spawn_file_actions_init(&actions);
                posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
                posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
                posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);

                char *argv[] { (char*)"ffmpeg", (char*)"-hide_banner", (char*)"-encoders", nullptr };
                pid_t pid;

                if (posix_spawnp(&pid, "ffmpeg", &actions, nullptr, argv, environ) == 0)
                {
                    close(fds[1]);
                    char buf[4096];
                    ssize_t n;

                    while ((n = read(fds[0], buf, sizeof(buf))) > 0)
                        out.append(buf, size_t(n));

                    int status;
                    waitpid(pid, &status, 0);
                }
                else
                    close(fds[1]);

                close(fds[0]);
                posix_spawn_file_actions_destroy(&actions);
            }

            if (out.find(" libx264 ") != std::string::npos)
                args = { "-c:v", "libx264", "-preset", "veryfast", "-crf", "20", "-pix_fmt", "yuv420p" };
            else if (out.find(" libopenh264 ") != std::string::npos)
                args = { "-c:v", "libopenh264", "-b:v", "12M", "-pix_fmt", "yuv420p" };
            else if (out.find(" mpeg4 ") != std::string::npos)
                args = { "-c:v", "mpeg4", "-q:v", "3", "-pix_fmt", "yuv420p" };
        });

        return args;
    }

    bool WriteAll(int fd, const void *data, size_t size) noexcept
    {
        const char *p { static_cast<const char*>(data) };

        while (size > 0)
        {
            const ssize_t n { write(fd, p, size) };

            if (n < 0)
            {
                if (errno == EINTR)
                    continue;

                return false;
            }

            p += n;
            size -= size_t(n);
        }

        return true;
    }

    void Finished(std::shared_ptr<Recording> rec, bool ok) noexcept;

    // Writes the frames to ffmpeg as they come (timestamped as they're read, see -use_wallclock_as_timestamps)
    void Writer(std::shared_ptr<Recording> rec) noexcept
    {
        pid_t pid { -1 };
        int fd { -1 };
        bool ok { true };
        SkISize size {};
        auto lastWrite { Clock::now() };
        std::shared_ptr<SkBitmap> frame;

        const auto launch = [&](const SkBitmap &bitmap) -> bool {
            const auto encoder { EncoderArgs() };

            if (encoder.empty())
            {
                rec->error = "ffmpeg isn't installed (or has no H.264 encoder)";
                return false;
            }

            size = bitmap.dimensions();
            const char *pixFmt { bitmap.colorType() == kBGRA_8888_SkColorType ? "bgra" : "rgba" };

            std::vector<std::string> args { "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
                "-use_wallclock_as_timestamps", "1", "-thread_queue_size", "64",
                "-f", "rawvideo", "-pixel_format", pixFmt, "-video_size", std::format("{}x{}", size.width(), size.height()),
                "-i", "pipe:0" };

            if (rec->req.audio)
            {
                for (const char *a : { "-thread_queue_size", "1024", "-f", "pulse", "-i", "default" })
                    args.push_back(a);
            }

            // Even sizes (yuv420p), constant frame rate
            for (const char *a : { "-vf", "crop=trunc(iw/2)*2:trunc(ih/2)*2", "-fps_mode", "cfr", "-r" })
                args.push_back(a);

            args.push_back(std::to_string(FrameRate));
            args.insert(args.end(), encoder.begin(), encoder.end());

            if (rec->req.audio)
                for (const char *a : { "-c:a", "aac", "-b:a", "160k" })
                    args.push_back(a);

            args.push_back("-movflags");
            args.push_back("+faststart");
            args.push_back(rec->path.string());

            std::vector<char*> argv;

            for (auto &a : args)
                argv.push_back(a.data());

            argv.push_back(nullptr);

            int fds[2];

            if (pipe2(fds, O_CLOEXEC) != 0)
                return false;

            posix_spawn_file_actions_t actions;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_adddup2(&actions, fds[0], STDIN_FILENO);
            posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);

            // Its own process group: Ctrl+C in a terminal that started the compositor never reaches it
            posix_spawnattr_t attr;
            posix_spawnattr_init(&attr);
            posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
            posix_spawnattr_setpgroup(&attr, 0);
            sigset_t none;
            sigemptyset(&none);
            posix_spawnattr_setsigmask(&attr, &none);

            const int r { posix_spawnp(&pid, "ffmpeg", &actions, &attr, argv.data(), environ) };
            posix_spawn_file_actions_destroy(&actions);
            posix_spawnattr_destroy(&attr);
            close(fds[0]);

            if (r != 0)
            {
                close(fds[1]);
                pid = -1;
                rec->error = "couldn't run ffmpeg";
                return false;
            }

            fd = fds[1];
            return true;
        };

        while (true)
        {
            bool stopping { false };

            {
                std::unique_lock lock { rec->mutex };

                // Woken by new frames; at least a few times a second, so a still screen has frames too
                rec->cv.wait_for(lock, std::chrono::milliseconds(250), [&]{ return rec->fresh || rec->stop; });
                stopping = rec->stop;

                if (rec->fresh)
                {
                    frame = rec->latest;
                    rec->fresh = false;
                }
            }

            if (!ok)
            {
                if (stopping)
                    break;

                continue;
            }

            if (frame && pid < 0 && !(ok = launch(*frame)))
                continue;

            if (frame && fd >= 0)
            {
                // Same size only (the output changed its mode: stopped, see Capture())
                if (frame->dimensions() == size)
                {
                    // At most the frame rate (the latest one wins)
                    const auto now { Clock::now() };
                    const auto wait { std::chrono::milliseconds(1000 / FrameRate) - (now - lastWrite) };

                    if (wait.count() > 0 && !stopping)
                        std::this_thread::sleep_for(wait);

                    lastWrite = Clock::now();
                    const size_t rowBytes { size_t(size.width()) * 4 };

                    for (Int32 y = 0; y < size.height() && ok; y++)
                        ok = WriteAll(fd, static_cast<const UInt8*>(frame->getPixels()) + y * frame->rowBytes(), rowBytes);

                    if (!ok)
                        rec->error = "ffmpeg stopped (see the compositor's log)";
                }
            }

            if (stopping)
                break;
        }

        if (fd >= 0)
            close(fd);

        int status { 0 };

        if (pid > 0)
        {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            {
                ok = false;

                if (rec->error.empty())
                    rec->error = "ffmpeg failed";
            }
        }
        else
        {
            ok = false;

            if (rec->error.empty())
                rec->error = "no frames";
        }

        MainQueue::Post([rec, ok]{ Finished(rec, ok); });
    }

    void Finished(std::shared_ptr<Recording> rec, bool ok) noexcept
    {
        if (rec->writer.joinable())
            rec->writer.join();

        Screenshot::Result result;

        if (!ok)
        {
            std::error_code ec;
            fs::remove(rec->path, ec);
            result.error = rec->error;
            Log(CZError, CZLN, "Screen recording failed: {}", rec->error);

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
            item.preview = rec->first;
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
}

ScreenRecorder::Request ScreenRecorder::FromSettings() noexcept
{
    const CaptureSettings s { CaptureSettings::Load() };
    Request req;
    req.audio = s.audio;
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

    if (!output)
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

    rec->req = std::move(req);

    // The cursor drawn by the compositor: its movements repaint the output (and it's drawn on the frames)
    rec->cursorPlaneWasEnabled = cursor()->isPlaneEnabled(output);

    if (rec->cursorPlaneWasEnabled)
        cursor()->enablePlane(output, false);

    s_rec = rec;
    rec->writer = std::thread(Writer, rec);

    if (rec->req.maxSeconds > 0)
    {
        if (!s_maxTimer)
            s_maxTimer = new CZTimer(); // Never destroyed: no timer outlives the event loop at exit

        s_maxTimer->setCallback([rec](CZTimer*){
            if (s_rec == rec)
                Stop();
        });
        s_maxTimer->start(rec->req.maxSeconds * 1000);
    }

    Log(CZInfo, CZLN, "Screen recording started ({} {}x{} at {},{})", output->name(), region.width(), region.height(), region.x(), region.y());
    output->repaint();
    CaptureBus::EmitRecordingChanged(true);
    CaptureUI::RecordingChanged();
    return true;
}

void ScreenRecorder::Stop() noexcept
{
    if (!s_rec)
        return;

    auto rec { std::move(s_rec) };

    if (s_maxTimer)
        s_maxTimer->stop();

    if (rec->cursorPlaneWasEnabled)
        for (auto *o : compositor()->outputs())
            if (o == rec->output)
                cursor()->enablePlane(o, true);

    {
        std::lock_guard lock { rec->mutex };
        rec->stop = true;
    }

    rec->cv.notify_all();
    Log(CZInfo, CZLN, "Screen recording stopped, saving {}", rec->path.string());
    CaptureBus::EmitRecordingChanged(false);
    CaptureUI::RecordingChanged();
}

bool ScreenRecorder::Active() noexcept
{
    return s_rec != nullptr;
}

void ScreenRecorder::PointerButton(bool pressed) noexcept
{
    if (!s_rec || !pressed || !s_rec->req.clicks)
        return;

    s_rec->clicks.push_back({ Clock::now(), cursor()->pos() });
    s_rec->output->repaint();
}

bool ScreenRecorder::Pending(Output &output) noexcept
{
    return s_rec && s_rec->output == &output;
}

void ScreenRecorder::OutputRemoved(Output &output) noexcept
{
    if (s_rec && s_rec->output == &output)
    {
        s_rec->cursorPlaneWasEnabled = false;
        Stop();
    }
}

void ScreenRecorder::Capture(Output &output) noexcept
{
    if (!s_rec || s_rec->output != &output)
        return;

    Recording &rec { *s_rec };
    auto frame { std::make_shared<SkBitmap>() };
    SkScalar scale { 1 };

    if (!Screenshot::ReadFrame(output, rec.region, *frame, scale))
        return;

    // Another mode (another size): the movie can't change its size, it ends here
    if (rec.frameSize.isEmpty())
        rec.frameSize = frame->dimensions();
    else if (rec.frameSize != frame->dimensions())
    {
        if (!rec.sizeChanged)
        {
            rec.sizeChanged = true;
            MainQueue::Post([]{ Stop(); });
        }

        return;
    }

    SkCanvas canvas { *frame };
    const SkRect region { SkRect::Make(rec.region) };
    const auto toFrame = [&](SkPoint p) { return SkPoint::Make((p.x() - region.x()) * scale, (p.y() - region.y()) * scale); };

    // Clicks: a circle fading out around where it was
    const auto now { Clock::now() };

    while (!rec.clicks.empty() && now - rec.clicks.front().time > std::chrono::milliseconds(ClickMs))
        rec.clicks.pop_front();

    for (const auto &click : rec.clicks)
    {
        const SkScalar t { std::chrono::duration<SkScalar, std::milli>(now - click.time).count() / SkScalar(ClickMs) };
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor(SkColorSetA(SK_ColorBLACK, U8CPU(90 * (1.f - t))));
        const SkPoint c { toFrame(click.pos) };
        const SkScalar r { ClickRadius * scale * (0.7f + 0.3f * t) };
        canvas.drawCircle(c, r, p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(2.f * scale);
        p.setColor(SkColorSetA(SK_ColorWHITE, U8CPU(200 * (1.f - t))));
        canvas.drawCircle(c, r, p);
    }

    // Repainted until they faded out
    if (!rec.clicks.empty())
        output.repaint();

    // The cursor (its pixels read once per image)
    if (rec.req.cursor && cursor()->isVisible() && cursor()->source())
    {
        auto image { cursor()->source()->image() };

        if (image && image != rec.cursorImage)
        {
            SkRect unused;
            rec.cursorImage = image;

            if (!Screenshot::ReadCursor(rec.cursorBitmap, unused))
                rec.cursorBitmap.reset();
        }

        if (image && !rec.cursorBitmap.empty())
        {
            const SkRect c { SkRect::Make(cursor()->rect()) };

            if (c.intersects(region))
            {
                const SkPoint tl { toFrame(SkPoint::Make(c.x(), c.y())) };
                canvas.drawImageRect(rec.cursorBitmap.asImage(), SkRect::MakeXYWH(tl.x(), tl.y(), c.width() * scale, c.height() * scale),
                                     SkSamplingOptions(SkFilterMode::kLinear));
            }
        }
    }

    {
        std::lock_guard lock { rec.mutex };

        if (rec.first.empty())
            rec.first = Shrink(*frame, 480);

        rec.latest = std::move(frame);
        rec.fresh = true;
    }

    rec.cv.notify_one();
}

void ScreenRecorder::Clear() noexcept
{
    if (!s_rec)
        return;

    auto rec { s_rec };
    rec->req.thumbnail = false;
    Stop();

    // Saved before leaving
    if (rec->writer.joinable())
        rec->writer.join();
}
