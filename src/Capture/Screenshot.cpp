#include <Capture/Screenshot.h>
#include <Capture/CaptureSettings.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/MainQueue.h>
#include <Core/Log.h>
#include <Core/SoundSettings.h>
#include <Core/CZTimer.h>
#include <Effects/Snapshot.h>
#include <Roles/ToplevelRole.h>
#include <Scene/Scene.h>
#include <Seat/Output.h>
#include <Louvre/LCompositor.h>
#include <Louvre/LLauncher.h>
#include <Louvre/Seat/LClipboard.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Cursor/LCursorSource.h>
#include <Louvre/Roles/LSurface.h>
#include <Ream/RImage.h>
#include <Ream/RMatrixUtils.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkStream.h>
#include <CZ/skia/core/SkData.h>
#include <CZ/skia/encode/SkPngEncoder.h>
#include <CZ/skia/encode/SkJpegEncoder.h>
#include <CZ/skia/encode/SkWebpEncoder.h>
#include <drm_fourcc.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace fs = std::filesystem;

namespace
{
    // A part of a capture: what an output showed (Screens, Rect) or the window (Window)
    struct Piece
    {
        SkBitmap bitmap;
        SkIRect rect {};      // Global coordinates (Window: its image, logical)
        SkScalar scale { 1 }; // Pixels per logical unit
        bool done { false };
    };

    struct Job
    {
        Screenshot::Request req;
        std::vector<Output*> outputs;      // Screens, Rect: the outputs to read, in order
        std::vector<SkIRect> regions;      // Their part of it (global coordinates)
        std::vector<Piece> pieces;         // Read so far (same order)
        Output *windowOutput { nullptr };  // Window: rendered on its paint thread
        SkIRect windowRect {};             // Window: the window (no shadow) in its image (logical)
        UInt64 serial { 0 };               // See Timeout()
        bool hasCursor { false };
        SkBitmap cursor;
        SkRect cursorRect {};
    };

    // An output that isn't painted (e.g. turned off) doesn't hold a capture forever
    constexpr UInt32 FramesTimeoutMs { 3000 };

    std::mutex s_mutex;
    std::unique_ptr<Job> s_job;           // The one whose frames are being read
    std::deque<Screenshot::Request> s_queue; // Waiting for it
    bool s_uiHidden { false };            // The capture interface hidden for it (see Take())

    void HideUI(bool hide) noexcept
    {
        // CZ_CRYSTALS_SCREENSHOT_SHOW_UI=1: the capture interface stays in screenshots (debugging,
        // pictures of it for documentation)
        static const bool showUI { getenv("CZ_CRYSTALS_SCREENSHOT_SHOW_UI") && getenv("CZ_CRYSTALS_SCREENSHOT_SHOW_UI")[0] == '1' };

        if (showUI || s_uiHidden == hide)
            return;

        s_uiHidden = hide;
        GetScene()->captureContent.setVisible(!hide);
    }

    std::string Lower(std::string s) noexcept
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return std::tolower(c); });
        return s;
    }

    // Runs argv, waits for it. Any thread
    bool Run(const std::vector<std::string> &args) noexcept
    {
        std::vector<char*> argv;

        for (const auto &a : args)
            argv.push_back(const_cast<char*>(a.c_str()));

        argv.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

        pid_t pid;
        const int r { posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ) };
        posix_spawn_file_actions_destroy(&actions);

        if (r != 0)
            return false;

        int status { 0 };

        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    void Finish(const Screenshot::Request &req, Screenshot::Result result) noexcept
    {
        if (!result.ok)
            Log(CZError, CZLN, "Screenshot failed: {}", result.error);
        else
            for (const auto &path : result.paths)
                Log(CZInfo, CZLN, "Screenshot saved to {}", path);

        if (req.done)
            req.done(result);
    }

    // Composes the pieces into the images to save, any thread
    std::vector<SkBitmap> Compose(Job &job) noexcept
    {
        std::vector<SkBitmap> images;

        const auto drawCursor = [&job](SkCanvas &canvas, const SkIRect &area, SkScalar scale) {
            if (!job.hasCursor || !SkRect::Make(area).intersects(job.cursorRect))
                return;

            const SkRect dst { SkRect::MakeXYWH((job.cursorRect.x() - area.x()) * scale, (job.cursorRect.y() - area.y()) * scale,
                                                job.cursorRect.width() * scale, job.cursorRect.height() * scale) };
            canvas.drawImageRect(job.cursor.asImage(), dst, SkSamplingOptions(SkFilterMode::kLinear));
        };

        switch (job.req.kind)
        {
        case Screenshot::Kind::Screens:
            for (auto &piece : job.pieces)
            {
                if (piece.bitmap.empty())
                    continue;

                if (job.hasCursor)
                {
                    SkCanvas canvas { piece.bitmap };
                    drawCursor(canvas, piece.rect, piece.scale);
                }

                images.push_back(piece.bitmap);
            }
            break;

        case Screenshot::Kind::Rect:
        {
            SkScalar scale { 0 };

            for (const auto &piece : job.pieces)
                if (!piece.bitmap.empty())
                    scale = std::max(scale, piece.scale);

            if (scale <= 0)
                break;

            const SkIRect &rect { job.req.rect };
            SkBitmap image;

            if (!image.tryAllocPixels(SkImageInfo::MakeN32Premul(SkScalarRoundToInt(rect.width() * scale), SkScalarRoundToInt(rect.height() * scale))))
                break;

            image.eraseColor(SK_ColorBLACK);
            SkCanvas canvas { image };

            for (const auto &piece : job.pieces)
            {
                if (piece.bitmap.empty())
                    continue;

                const SkRect dst { SkRect::MakeXYWH((piece.rect.x() - rect.x()) * scale, (piece.rect.y() - rect.y()) * scale,
                                                    piece.rect.width() * scale, piece.rect.height() * scale) };
                canvas.drawImageRect(piece.bitmap.asImage(), dst, SkSamplingOptions(SkFilterMode::kLinear));
            }

            drawCursor(canvas, rect, scale);
            images.push_back(image);
            break;
        }

        case Screenshot::Kind::Window:
        {
            if (job.pieces.empty() || job.pieces.front().bitmap.empty())
                break;

            auto &piece { job.pieces.front() };

            if (job.req.shadow || job.windowRect.isEmpty())
            {
                images.push_back(piece.bitmap);
                break;
            }

            // Without its shadow: the window only (its rounded corners stay transparent)
            const SkIRect crop { SkRect::MakeXYWH(job.windowRect.x() * piece.scale, job.windowRect.y() * piece.scale,
                                                  job.windowRect.width() * piece.scale, job.windowRect.height() * piece.scale).round() };
            SkBitmap cropped;

            if (piece.bitmap.extractSubset(&cropped, crop))
            {
                SkBitmap copy;

                if (copy.tryAllocPixels(cropped.info()) && cropped.readPixels(copy.pixmap()))
                    images.push_back(copy);
            }
            break;
        }
        }

        return images;
    }

    // Composes, encodes and delivers (or saves) a finished job. Its own thread
    void Process(std::unique_ptr<Job> job) noexcept
    {
        auto images { Compose(*job) };
        const auto &req { job->req };

        if (images.empty())
        {
            MainQueue::Post([req]{ Finish(req, { .error = "nothing was captured" }); });
            return;
        }

        // To the clipboard: the first image, as PNG
        if (req.dest == Screenshot::Dest::Clipboard)
        {
            auto png { Screenshot::Encode(images.front(), "png") };

            MainQueue::Post([req, png = std::move(png)]{
                if (png.empty())
                {
                    Finish(req, { .error = "couldn't encode the image" });
                    return;
                }

                const bool ok { seat()->clipboard()->setContent({ { "image/png", png } }) };

                if (ok)
                    Log(CZInfo, CZLN, "Screenshot copied to the clipboard");

                Finish(req, { .ok = ok, .error = ok ? "" : "couldn't set the clipboard" });
            });
            return;
        }

        // Files: explicit, or from the settings
        const CaptureSettings settings { CaptureSettings::Load() };
        std::vector<fs::path> paths;
        std::vector<std::string> types;

        if (!req.files.empty())
        {
            for (size_t i = 0; i < images.size() && i < req.files.size(); i++)
            {
                std::string type { req.type };

                if (type.empty())
                {
                    const std::string ext { Lower(req.files[i].extension().string()) };
                    type = ext.size() > 1 ? ext.substr(1) : std::string();
                }

                if (!CaptureSettings::ValidType(type))
                    type = settings.type;

                paths.push_back(req.files[i]);
                types.push_back(type == "jpeg" ? "jpg" : type == "tif" ? "tiff" : type);
            }
        }
        else
        {
            const fs::path dir { settings.locationDir() };

            if (dir.empty())
            {
                MainQueue::Post([req]{ Finish(req, { .error = "HOME isn't set" }); });
                return;
            }

            std::error_code ec;
            fs::create_directories(dir, ec);

            const std::string type { CaptureSettings::ValidType(req.type) ? req.type : settings.type };
            const std::string ext { type == "jpeg" ? "jpg" : type == "tif" ? "tiff" : type };
            const std::string base { Screenshot::BaseName("Screenshot") };

            for (size_t i = 0; i < images.size(); i++)
            {
                const std::string name { i == 0 ? base : std::format("{} ({})", base, i + 1) };
                paths.push_back(Screenshot::FreePath(dir, name, ext));
                types.push_back(ext);
            }
        }

        std::vector<std::string> data;

        for (size_t i = 0; i < paths.size(); i++)
            data.push_back(Screenshot::Encode(images[i], types[i]));

        // Saved once the floating thumbnail goes away: kept in memory meanwhile (a single image)
        const bool deferred { req.thumbnail && paths.size() == 1 && !data.front().empty() };

        // Its preview, small
        SkBitmap preview;

        if (req.thumbnail && !images.empty())
        {
            const SkBitmap &full { images.front() };
            const SkScalar k { std::min(1.f, 480.f / SkScalar(std::max(full.width(), full.height()))) };
            const SkISize size { std::max(1, SkScalarRoundToInt(full.width() * k)), std::max(1, SkScalarRoundToInt(full.height() * k)) };

            if (preview.tryAllocPixels(SkImageInfo::MakeN32Premul(size)))
            {
                preview.eraseColor(SK_ColorTRANSPARENT);
                SkCanvas canvas { preview };
                canvas.drawImageRect(full.asImage(), SkRect::Make(size), SkSamplingOptions(SkCubicResampler::Mitchell()));
            }
        }

        Screenshot::Result result { .ok = true };

        if (!deferred)
        {
            for (size_t i = 0; i < paths.size(); i++)
            {
                if (data[i].empty() || !Screenshot::WriteFile(paths[i], data[i]))
                {
                    result.ok = false;
                    result.error = std::format("couldn't save {}", paths[i].string());
                    break;
                }

                result.paths.push_back(paths[i].string());
            }
        }

        MainQueue::Post([req, result, deferred, preview = std::move(preview), path = paths.front(), data = deferred ? std::move(data.front()) : std::string()]() mutable {
            const bool open { req.dest == Screenshot::Dest::Open };

            if (!result.ok)
            {
                Finish(req, result);
                return;
            }

            if (req.thumbnail && !preview.empty())
            {
                FloatingThumbnail::Item item;
                item.preview = std::move(preview);
                item.path = path;
                item.data = std::move(data);
                item.open = open;
                item.openWith = req.openWith;
                item.done = [req, result, deferred, path](bool saved) {
                    Screenshot::Result r { result };

                    if (deferred)
                    {
                        if (saved)
                            r.paths = { path.string() };
                        else
                        {
                            r.ok = false;
                            r.error = "deleted";
                        }
                    }

                    Finish(req, r);
                };
                FloatingThumbnail::Show(std::move(item));
                return;
            }

            if (open)
                for (const auto &p : result.paths)
                    Screenshot::Open(p, req.openWith);

            Finish(req, result);
        });
    }

    // Starts the next request (main thread, nothing in progress)
    void StartNext() noexcept;

    // Every piece read (or given up): the rest in a thread, the next request can start
    void Dispatch(std::unique_ptr<Job> job) noexcept
    {
        // Never touched off the main thread (weak references aren't thread safe)
        job->req.window.reset();
        HideUI(false);
        std::thread(Process, std::move(job)).detach();
        MainQueue::Post([]{ StartNext(); });
    }

    // Main thread only (never destroyed: no timer outlives the event loop at exit)
    CZTimer &Timeout() noexcept
    {
        static CZTimer *timer { new CZTimer() };
        return *timer;
    }

    void Begin(Screenshot::Request req) noexcept
    {
        auto job { std::make_unique<Job>() };
        const auto &outputs { compositor()->outputs() };

        switch (req.kind)
        {
        case Screenshot::Kind::Screens:
            if (req.outputs.empty())
            {
                for (auto *o : outputs)
                {
                    job->outputs.push_back(static_cast<Output*>(o));
                    job->regions.push_back(o->rect());
                }
            }
            else
            {
                for (const auto &name : req.outputs)
                    for (auto *o : outputs)
                        if (o->name() == name)
                        {
                            job->outputs.push_back(static_cast<Output*>(o));
                            job->regions.push_back(o->rect());
                        }
            }
            break;

        case Screenshot::Kind::Rect:
            for (auto *o : outputs)
            {
                SkIRect region;

                if (region.intersect(o->rect(), req.rect))
                {
                    job->outputs.push_back(static_cast<Output*>(o));
                    job->regions.push_back(region);
                }
            }
            break;

        case Screenshot::Kind::Window:
        {
            auto *toplevel { req.window.get() };

            if (!toplevel || !toplevel->surface()->mapped())
                break;

            // Rendered on an output it's on (any, if it's on none: e.g. another workspace's)
            for (auto *o : toplevel->surface()->outputs())
            {
                job->windowOutput = static_cast<Output*>(o);
                break;
            }

            if (!job->windowOutput && !outputs.empty())
                job->windowOutput = static_cast<Output*>(outputs.front());

            break;
        }
        }

        if (job->outputs.empty() && !job->windowOutput)
        {
            Finish(req, { .error = req.kind == Screenshot::Kind::Window ? "no such window" : "nothing to capture there" });
            StartNext();
            return;
        }

        job->pieces.resize(std::max<size_t>(1, job->outputs.size()));

        if (req.sound)
            SoundSettings::PlayInterfaceSound("screen-capture");

        // A previous screenshot's floating thumbnail: saved now (it'd be in this one)
        FloatingThumbnail::Flush();

        job->req = std::move(req);

        {
            std::lock_guard lock { s_mutex };
            s_job = std::move(job);
        }

        // The capture interface isn't in it (it's in every output's frame, the window too)
        if (s_job->req.kind != Screenshot::Kind::Window)
            HideUI(true);

        static UInt64 serial { 0 };
        s_job->serial = ++serial;

        Timeout().setCallback([serial = s_job->serial](CZTimer*){
            std::unique_ptr<Job> late;

            {
                std::lock_guard lock { s_mutex };

                if (!s_job || s_job->serial != serial)
                    return;

                Log(CZWarning, CZLN, "Screenshot: some outputs weren't painted, captured without them");
                late = std::move(s_job);
            }

            Dispatch(std::move(late));
        });
        Timeout().start(FramesTimeoutMs);

        if (s_job->windowOutput)
            s_job->windowOutput->repaint();

        for (auto *o : s_job->outputs)
            o->repaint();
    }

    void StartNext() noexcept
    {
        if (s_job || s_queue.empty())
            return;

        auto req { std::move(s_queue.front()) };
        s_queue.pop_front();
        Begin(std::move(req));
    }
}

Screenshot::Request Screenshot::FromSettings(Kind kind, bool clipboard) noexcept
{
    const CaptureSettings s { CaptureSettings::Load() };
    Request req;
    req.kind = kind;
    req.shadow = !s.disableShadow;
    req.cursor = s.showCursor && kind != Kind::Window;
    req.sound = !s.disableSound;
    req.type = s.type;

    if (clipboard || s.target == CaptureSettings::Target::Clipboard)
        req.dest = Dest::Clipboard;
    else
    {
        req.dest = s.target == CaptureSettings::Target::Preview ? Dest::Open : Dest::File;
        req.thumbnail = s.showThumbnail;
    }

    return req;
}

void Screenshot::Take(Request request) noexcept
{
    s_queue.push_back(std::move(request));
    StartNext();
}

bool Screenshot::Busy() noexcept
{
    return s_job != nullptr || !s_queue.empty();
}

bool Screenshot::Pending(Output &output) noexcept
{
    std::lock_guard lock { s_mutex };

    if (!s_job)
        return false;

    if (s_job->windowOutput == &output)
        return true;

    for (size_t i = 0; i < s_job->outputs.size(); i++)
        if (s_job->outputs[i] == &output && !s_job->pieces[i].done)
            return true;

    return false;
}

void Screenshot::Capture(Output &output) noexcept
{
    std::unique_ptr<Job> finished;

    {
        std::lock_guard lock { s_mutex };

        if (!s_job)
            return;

        Job &job { *s_job };
        bool read { false };

        if (job.windowOutput == &output)
        {
            job.windowOutput = nullptr;
            read = true;

            auto *toplevel { static_cast<ToplevelRole*>(job.req.window.get()) };
            Piece &piece { job.pieces.front() };
            piece.done = true;

            if (toplevel && toplevel->surface()->mapped())
            {
                // At the largest scale of the outputs it's on
                Int32 scale { Int32(std::ceil(output.scale())) };

                for (auto *o : toplevel->surface()->outputs())
                    scale = std::max(scale, Int32(std::ceil(o->scale())));

                SkIRect margins;
                auto image { Snapshot::Toplevel(*toplevel, scale, margins) };

                if (image)
                {
                    const SkISize size { image->size() };

                    if (piece.bitmap.tryAllocPixels(SkImageInfo::Make(size, kBGRA_8888_SkColorType, kPremul_SkAlphaType)))
                    {
                        RFormat format { DRM_FORMAT_ARGB8888 };

                        if (!image->readFormats().contains(format))
                        {
                            format = DRM_FORMAT_ABGR8888;
                            piece.bitmap.allocPixels(SkImageInfo::Make(size, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
                        }

                        if (!image->readPixels({ .offset = { 0, 0 }, .stride = UInt32(piece.bitmap.rowBytes()),
                                                 .pixels = static_cast<UInt8*>(piece.bitmap.getPixels()),
                                                 .region = SkRegion(SkIRect::MakeSize(size)), .format = format }))
                            piece.bitmap.reset();
                    }

                    piece.scale = SkScalar(scale);
                    const SkISize logical { SkScalarRoundToInt(size.width() / SkScalar(scale)), SkScalarRoundToInt(size.height() / SkScalar(scale)) };
                    piece.rect = SkIRect::MakeSize(logical);

                    // The window without the shadow: the decorations' (margins), or the client's (outside its geometry)
                    const Int32 titlebar { toplevel->titlebarHeight() };
                    const SkIRect &geo { toplevel->windowGeometry() };

                    if (!margins.isEmpty() || titlebar > 0)
                        job.windowRect = SkIRect::MakeXYWH(margins.left(), margins.top(), toplevel->surface()->size().width(),
                                                           toplevel->surface()->size().height() + titlebar);
                    else if (!geo.isEmpty())
                        job.windowRect = geo;
                }
            }
        }

        for (size_t i = 0; i < job.outputs.size(); i++)
        {
            if (job.outputs[i] != &output || job.pieces[i].done)
                continue;

            Piece &piece { job.pieces[i] };
            piece.done = true;
            piece.rect = job.regions[i];
            read = true;

            if (!ReadFrame(output, job.regions[i], piece.bitmap, piece.scale))
                piece.bitmap.reset();

            // Where the cursor is now (the pieces are read within a few frames)
            if (job.req.cursor && !job.hasCursor)
                job.hasCursor = ReadCursor(job.cursor, job.cursorRect);
        }

        if (!read)
            return;

        if (job.windowOutput)
            return;

        for (const auto &piece : job.pieces)
            if (!piece.done)
                return;

        finished = std::move(s_job);
    }

    Dispatch(std::move(finished));
}

bool Screenshot::ReadFrame(Output &output, const SkIRect &region, SkBitmap &bitmap, SkScalar &scale) noexcept
{
    auto image { output.image() };

    if (!image || region.isEmpty())
        return false;

    const SkISize size { image->size() };
    const bool rotated { CZ::Is90Transform(output.transform()) };
    const SkIRect outputRect { output.rect() };

    if (outputRect.isEmpty())
        return false;

    scale = SkScalar(rotated ? size.height() : size.width()) / SkScalar(outputRect.width());

    // Global → buffer pixels (as rendered, see Output::paintGL())
    const SkMatrix toBuffer { RMatrixUtils::VirtualToImage(output.transform(), SkRect::Make(outputRect), SkRect::Make(size)) };
    SkIRect bufferRect { toBuffer.mapRect(SkRect::Make(region)).roundOut() };

    if (!bufferRect.intersect(SkIRect::MakeSize(size)))
        return false;

    RFormat format { DRM_FORMAT_ARGB8888 };
    SkColorType colorType { kBGRA_8888_SkColorType };

    if (!image->readFormats().contains(format))
    {
        format = DRM_FORMAT_ABGR8888;
        colorType = kRGBA_8888_SkColorType;
    }

    SkBitmap raw;

    if (!raw.tryAllocPixels(SkImageInfo::Make(bufferRect.size(), colorType, kOpaque_SkAlphaType)))
    {
        Log(CZError, CZLN, "Screenshot: out of memory");
        return false;
    }

    if (!image->readPixels({ .offset = bufferRect.topLeft(), .stride = UInt32(raw.rowBytes()),
                             .pixels = static_cast<UInt8*>(raw.getPixels()),
                             .region = SkRegion(SkIRect::MakeSize(bufferRect.size())), .format = format }))
    {
        Log(CZError, CZLN, "Screenshot: couldn't read the image of output {}", output.name());
        return false;
    }

    const SkISize shotSize { std::max(1, SkScalarRoundToInt(region.width() * scale)), std::max(1, SkScalarRoundToInt(region.height() * scale)) };

    // Not transformed, whole pixels: as read
    if (output.transform() == CZTransform::Normal && shotSize == bufferRect.size())
    {
        bitmap = std::move(raw);
        return true;
    }

    // Shot pixels → global → buffer → raw pixels
    SkMatrix shotToRaw { SkMatrix::Translate(-bufferRect.x(), -bufferRect.y()) };
    shotToRaw.preConcat(toBuffer);
    shotToRaw.preTranslate(region.x(), region.y());
    shotToRaw.preScale(region.width() / SkScalar(shotSize.width()), region.height() / SkScalar(shotSize.height()));

    SkMatrix rawToShot;

    if (!shotToRaw.invert(&rawToShot))
        return false;

    SkBitmap shot;

    if (!shot.tryAllocPixels(SkImageInfo::Make(shotSize, colorType, kOpaque_SkAlphaType)))
    {
        Log(CZError, CZLN, "Screenshot: out of memory");
        return false;
    }

    shot.eraseColor(SK_ColorBLACK);
    SkCanvas canvas { shot };
    canvas.concat(rawToShot);
    canvas.drawImage(raw.asImage(), 0, 0, SkSamplingOptions(SkFilterMode::kLinear));
    bitmap = std::move(shot);
    return true;
}

bool Screenshot::ReadCursor(SkBitmap &bitmap, SkRect &rect) noexcept
{
    auto *c { cursor() };

    if (!c || !c->isVisible() || !c->source())
        return false;

    auto image { c->source()->image() };

    if (!image)
        return false;

    const SkISize size { image->size() };

    if (size.isEmpty())
        return false;

    RFormat format { DRM_FORMAT_ARGB8888 };
    SkColorType colorType { kBGRA_8888_SkColorType };

    if (!image->readFormats().contains(format))
    {
        format = DRM_FORMAT_ABGR8888;
        colorType = kRGBA_8888_SkColorType;
    }

    if (!bitmap.tryAllocPixels(SkImageInfo::Make(size, colorType, kPremul_SkAlphaType)))
        return false;

    if (!image->readPixels({ .offset = { 0, 0 }, .stride = UInt32(bitmap.rowBytes()),
                             .pixels = static_cast<UInt8*>(bitmap.getPixels()),
                             .region = SkRegion(SkIRect::MakeSize(size)), .format = format }))
        return false;

    rect = SkRect::Make(c->rect());
    return !rect.isEmpty();
}

std::string Screenshot::BaseName(const std::string &defaultName) noexcept
{
    const CaptureSettings s { CaptureSettings::Load() };
    std::string name { defaultName };

    // A custom name for screenshots (recordings keep theirs)
    if (!s.name.empty() && defaultName == "Screenshot")
        name = s.name;

    if (!s.includeDate)
        return name;

    char time[64];
    const std::time_t now { std::time(nullptr) };
    std::tm local {};
    localtime_r(&now, &local);
    std::strftime(time, sizeof(time), "%Y-%m-%d at %H.%M.%S", &local);
    return name + " " + time;
}

fs::path Screenshot::FreePath(const fs::path &dir, const std::string &base, const std::string &ext) noexcept
{
    std::error_code ec;
    fs::path path { dir / (base + "." + ext) };

    for (int n { 2 }; fs::exists(path, ec); n++)
        path = dir / std::format("{} ({}).{}", base, n, ext);

    return path;
}

std::string Screenshot::ShellQuote(const std::string &str) noexcept
{
    std::string out { "'" };

    for (char c : str)
    {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }

    return out + "'";
}

void Screenshot::Open(const std::string &path, const std::string &desktopId) noexcept
{
    if (desktopId.empty())
        LLauncher::launch("xdg-open " + ShellQuote(path));
    else
    {
        std::string id { desktopId };

        if (id.ends_with(".desktop"))
            id.resize(id.size() - 8);

        LLauncher::launch("gtk-launch " + ShellQuote(id) + " " + ShellQuote(path));
    }
}

std::string Screenshot::Encode(const SkBitmap &bitmap, const std::string &type) noexcept
{
    SkDynamicMemoryWStream stream;

    if (type == "png")
    {
        SkPngEncoder::Options options;
        options.fZLibLevel = 3; // Fast: screenshots are big, and the size barely changes

        if (!SkPngEncoder::Encode(&stream, bitmap.pixmap(), options))
            return {};
    }
    else if (type == "jpg" || type == "jpeg")
    {
        // No transparency: over white (a window's shadow, its rounded corners)
        SkBitmap opaque;

        if (!opaque.tryAllocPixels(SkImageInfo::MakeN32(bitmap.width(), bitmap.height(), kOpaque_SkAlphaType)))
            return {};

        opaque.eraseColor(SK_ColorWHITE);
        SkCanvas { opaque }.drawImage(bitmap.asImage(), 0, 0);

        SkJpegEncoder::Options options;
        options.fQuality = 92;

        if (!SkJpegEncoder::Encode(&stream, opaque.pixmap(), options))
            return {};
    }
    else if (type == "webp")
    {
        SkWebpEncoder::Options options;
        options.fCompression = SkWebpEncoder::Compression::kLossless;
        options.fQuality = 40.f; // Effort (lossless)

        if (!SkWebpEncoder::Encode(&stream, bitmap.pixmap(), options))
            return {};
    }
    else
    {
        // TIFF, BMP, GIF: converted from PNG by ffmpeg
        char dir[] { "/tmp/cz-screenshot-XXXXXX" };

        if (!mkdtemp(dir))
            return {};

        const fs::path png { fs::path(dir) / "in.png" }, out { fs::path(dir) / ("out." + type) };
        std::string data { Encode(bitmap, "png") };
        std::string result;

        if (!data.empty() && WriteFile(png, data))
        {
            std::vector<std::string> args { "ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-i", png.string() };

            if (type == "gif")
            {
                args.push_back("-filter_complex");
                args.push_back("split[a][b];[a]palettegen=reserve_transparent=1[p];[b][p]paletteuse");
            }

            args.push_back(out.string());

            if (Run(args))
            {
                std::ifstream in { out, std::ios::binary };
                std::ostringstream ss;
                ss << in.rdbuf();
                result = ss.str();
            }
            else
                Log(CZError, CZLN, "Screenshot: ffmpeg couldn't write {} (is it installed?)", type);
        }

        std::error_code ec;
        fs::remove_all(dir, ec);
        return result;
    }

    auto skData { stream.detachAsData() };
    return std::string(static_cast<const char*>(skData->data()), skData->size());
}

bool Screenshot::WriteFile(const fs::path &path, const std::string &data) noexcept
{
    std::error_code ec;

    if (path.has_parent_path())
        fs::create_directories(path.parent_path(), ec);

    // Written under a temporary name: the desktop never shows a partial file
    const fs::path tmp { path.parent_path() / ("." + path.filename().string() + ".part") };

    {
        std::ofstream out { tmp, std::ios::binary | std::ios::trunc };

        if (!out || !out.write(data.data(), std::streamsize(data.size())) || !out.flush())
        {
            out.close();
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
