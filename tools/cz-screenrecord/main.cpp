/*
 * cz-screenrecord: records the screen into a movie, keeping the compositor as idle as possible.
 *
 * The compositor copies (only what changed of) the screen into buffers on its GPU
 * (ext-image-copy-capture-v1); this process encodes them with the most efficient encoder that
 * works (see Encoders.h), in a thread of its own. Frames come only when something changes, at
 * most at the frame rate. Stops on SIGINT or SIGTERM (or after --seconds).
 */

#include "Capture.h"
#include "Encoders.h"
#include "Muxer.h"

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <fstream>
#include <getopt.h>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/sysmacros.h>
#include <sys/timerfd.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <xf86drm.h>

extern "C" {
#include <libavutil/log.h>
}

using namespace Rec;

bool Rec::Verbose { false };

std::string Rec::RenderNode(dev_t device) noexcept
{
    drmDevicePtr dev { nullptr };

    if (drmGetDeviceFromDevId(device, 0, &dev) != 0 || !dev)
        return {};

    std::string node;

    if (dev->available_nodes & (1 << DRM_NODE_RENDER))
        node = dev->nodes[DRM_NODE_RENDER];

    drmFreeDevice(&dev);
    return node;
}

uint32_t Rec::Vendor(const std::string &node) noexcept
{
    if (node.empty())
        return 0;

    const std::string name { node.substr(node.find_last_of('/') + 1) };
    std::ifstream file { "/sys/class/drm/" + name + "/device/vendor" };
    uint32_t vendor { 0 };
    file >> std::hex >> vendor;
    return vendor;
}

static void Usage() noexcept
{
    std::puts(
        "Usage: cz-screenrecord [options] FILE.mov\n"
        "Records the screen until SIGINT or SIGTERM.\n\n"
        "  -o, --output NAME     The screen (wl_output name), the first one by default\n"
        "  -c, --crop X,Y,W,H    Only this part of it (in buffer pixels)\n"
        "  -r, --fps N           At most N frames per second (30), 0: as often as the screen\n"
        "                        is repainted (its refresh rate)\n"
        "  -a, --audio           Also the microphone\n"
        "  -n, --no-cursor       Without the cursor\n"
        "  -t, --seconds S       Stop after S seconds\n"
        "  -e, --encoder E       auto (default), vaapi, nvenc or cpu\n"
        "  -v, --verbose\n"
        "  -h, --help\n\n"
        "Prints \"encoder: NAME\" once recording.");
}

static bool ParseArgs(int argc, char *argv[], Config &config) noexcept
{
    static const option options[] {
        { "output", required_argument, nullptr, 'o' },
        { "crop", required_argument, nullptr, 'c' },
        { "fps", required_argument, nullptr, 'r' },
        { "audio", no_argument, nullptr, 'a' },
        { "no-cursor", no_argument, nullptr, 'n' },
        { "seconds", required_argument, nullptr, 't' },
        { "encoder", required_argument, nullptr, 'e' },
        { "verbose", no_argument, nullptr, 'v' },
        { "help", no_argument, nullptr, 'h' },
        { nullptr, 0, nullptr, 0 }
    };

    int opt;

    while ((opt = getopt_long(argc, argv, "o:c:r:ant:e:vh", options, nullptr)) != -1)
    {
        switch (opt)
        {
        case 'o': config.output = optarg; break;
        case 'c':
            if (std::sscanf(optarg, "%d,%d,%d,%d", &config.crop.x, &config.crop.y, &config.crop.width, &config.crop.height) != 4)
                return false;
            break;
        case 'r': config.fps = std::clamp(std::atoi(optarg), 0, 1000); break;
        case 'a': config.audio = true; break;
        case 'n': config.cursor = false; break;
        case 't': config.seconds = std::atof(optarg); break;
        case 'e': config.encoder = optarg; break;
        case 'v': config.verbose = true; break;
        default: return false;
        }
    }

    if (optind != argc - 1)
        return false;

    config.file = argv[optind];
    return config.encoder == "auto" || config.encoder == "vaapi" || config.encoder == "nvenc" || config.encoder == "cpu";
}

namespace
{
    // Encodes the buffers handed to it, one after another
    class Worker
    {
    public:
        struct Done { Buffer *buffer; bool ok; };

        Worker(Muxer &muxer) noexcept : m_muxer(muxer)
        {
            m_event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
            m_thread = std::thread([this]{ run(); });
        }

        ~Worker() noexcept
        {
            {
                std::lock_guard lock { m_mutex };
                m_quit = true;
            }

            m_cv.notify_all();
            m_thread.join();
            close(m_event);
        }

        int fd() const noexcept { return m_event; }

        void setEncoder(Encoder *encoder) noexcept
        {
            std::lock_guard lock { m_mutex };
            m_encoder = encoder;
        }

        void push(Buffer &buffer, int64_t ptsUs) noexcept
        {
            {
                std::lock_guard lock { m_mutex };
                m_jobs.push_back({ &buffer, ptsUs });
            }

            m_cv.notify_all();
        }

        std::vector<Done> take() noexcept
        {
            uint64_t n;
            [[maybe_unused]] auto r { read(m_event, &n, sizeof(n)) };
            std::lock_guard lock { m_mutex };
            return std::exchange(m_done, {});
        }

        // Waits until every job is done
        void drain() noexcept
        {
            std::unique_lock lock { m_mutex };
            m_cv.wait(lock, [this]{ return m_jobs.empty() && !m_busy; });
        }

        bool packet(AVCodecContext *codec, AVPacket *packet) noexcept
        {
            m_packets++;
            return m_muxer.writeVideo(codec, packet);
        }

        std::atomic<int> m_frames { 0 }, m_packets { 0 };

    private:
        struct Job { Buffer *buffer; int64_t ptsUs; };

        void run() noexcept
        {
            const Encoder::PacketFn out { [this](AVCodecContext *c, AVPacket *p){ return packet(c, p); } };
            std::unique_lock lock { m_mutex };

            while (true)
            {
                m_cv.wait(lock, [this]{ return m_quit || !m_jobs.empty(); });

                if (m_jobs.empty())
                    return;

                const Job job { m_jobs.front() };
                m_jobs.pop_front();
                m_busy = true;
                Encoder *encoder { m_encoder };
                lock.unlock();

                const int64_t t0 { NowUs() };
                const bool ok { encoder && encoder->encode(*job.buffer, job.ptsUs, out) };
                Debug("frame {} at {:.3f} s: {:.1f} ms", m_frames.load(), job.ptsUs / 1e6, (NowUs() - t0) / 1e3);
                m_frames++;

                lock.lock();
                m_busy = false;
                m_done.push_back({ job.buffer, ok });
                const uint64_t one { 1 };
                [[maybe_unused]] auto r { write(m_event, &one, sizeof(one)) };
                m_cv.notify_all();
            }
        }

        Muxer &m_muxer;
        std::thread m_thread;
        std::mutex m_mutex;
        std::condition_variable m_cv;
        std::deque<Job> m_jobs;
        std::vector<Done> m_done;
        Encoder *m_encoder { nullptr };
        bool m_busy { false }, m_quit { false };
        int m_event { -1 };
    };
}

int main(int argc, char *argv[])
{
    Config config;

    if (!ParseArgs(argc, argv, config))
    {
        Usage();
        return 2;
    }

    Verbose = config.verbose;
    av_log_set_level(Verbose ? AV_LOG_WARNING : AV_LOG_ERROR);

    // Stopped through a signalfd (from the loop)
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigprocmask(SIG_BLOCK, &signals, nullptr);
    const int signalFd { signalfd(-1, &signals, SFD_CLOEXEC | SFD_NONBLOCK) };
    signal(SIGPIPE, SIG_IGN);

    Capture capture;

    if (!capture.connect(config))
        return 1;

    const Setup &setup { capture.setup() };
    Muxer muxer { config };

    auto candidates { Candidates(config, setup) };
    size_t current { 0 };
    bool confirmed { false }; // The encoder encoded a frame
    Worker worker { muxer };
    constexpr int BufferCount { 3 };

    // The next encoder that opens and reads the buffers, from candidates[from]
    const auto pickEncoder = [&](size_t from) -> bool {
        worker.setEncoder(nullptr);
        capture.freeBuffers();

        for (current = from; current < candidates.size(); current++)
        {
            auto &enc { *candidates[current] };

            if (!enc.open(setup))
            {
                Debug("{}: not available", enc.name());
                candidates[current].reset();
                continue;
            }

            const auto mods { enc.modifiers(setup) };

            if (!capture.allocate(mods, enc.wantsShm(), BufferCount))
            {
                Debug("{}: can't allocate buffers it reads", enc.name());
                capture.freeBuffers();
                candidates[current].reset();
                continue;
            }

            bool imported { true };

            for (auto &b : capture.buffers())
                imported = imported && enc.import(*b);

            if (!imported)
            {
                Debug("{}: can't read the buffers", enc.name());
                capture.freeBuffers();
                candidates[current].reset();
                continue;
            }

            worker.setEncoder(&enc);
            return true;
        }

        return false;
    };

    if (!pickEncoder(0))
    {
        Log("no encoder works");
        return 1;
    }

    // The movie starts now (with the first frame, asked for right away)
    const int64_t startUs { NowUs() };

    if (config.audio)
        muxer.startAudio(startUs);

    bool stopping { false };
    int sent { 0 }; // Frames handed to the encoder
    int64_t lastRequestUs { 0 }, lastPtsUs { -1 };
    // 0: no limit (a frame per repaint: Louvre copies at most one per frame shown)
    const int64_t frameUs { config.fps > 0 ? 1000000 / config.fps : 0 };
    const int timer { timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK) };
    bool timerArmed { false };

    capture.onStopped = [&]{ stopping = true; };

    capture.onReady = [&](Buffer &buffer, int64_t timeUs) {
        // Strictly increasing timestamps (from the start)
        int64_t pts { lastPtsUs < 0 ? 0 : timeUs - startUs };

        if (pts <= lastPtsUs)
            pts = lastPtsUs + 1000;

        lastPtsUs = pts;
        sent++;
        worker.push(buffer, pts);
    };

    capture.onFailed = [&](Buffer&, bool retry) {
        if (!retry)
        {
            Log("the compositor can't copy the screen into the buffers");

            if (!confirmed)
            {
                sent = 0;
                worker.setEncoder(nullptr);
                candidates[current].reset();

                if (pickEncoder(current + 1))
                    return;
            }

            stopping = true;
        }
    };

    // Asks for the next frame when one may come (one at a time, at most at the frame rate)
    const auto requestNext = [&] {
        if (stopping || capture.pending() || (!confirmed && sent > 0))
            return;

        const int64_t now { NowUs() };

        if (lastRequestUs && now < lastRequestUs + frameUs)
        {
            if (!timerArmed)
            {
                const int64_t wait { lastRequestUs + frameUs - now };
                itimerspec spec {};
                spec.it_value.tv_sec = wait / 1000000;
                spec.it_value.tv_nsec = (wait % 1000000) * 1000;
                timerfd_settime(timer, 0, &spec, nullptr);
                timerArmed = true;
            }
            return;
        }

        for (auto &b : capture.buffers())
        {
            if (!b->busy)
            {
                lastRequestUs = now;
                capture.request(*b);
                return;
            }
        }
        // All being encoded: asked again once one is done
    };

    requestNext();
    const int64_t endUs { config.seconds > 0 ? startUs + int64_t(config.seconds * 1e6) : 0 };

    while (!stopping)
    {
        capture.flush();

        if (!capture.prepareRead())
            break;

        pollfd fds[] {
            { capture.fd(), POLLIN, 0 },
            { signalFd, POLLIN, 0 },
            { worker.fd(), POLLIN, 0 },
            { timer, POLLIN, 0 },
        };

        int timeout { -1 };

        if (endUs)
            timeout = int(std::max<int64_t>(0, (endUs - NowUs()) / 1000));

        if (poll(fds, 4, timeout) < 0 && errno != EINTR)
        {
            capture.cancelRead();
            break;
        }

        if (fds[0].revents & POLLIN)
        {
            if (!capture.dispatch())
            {
                Log("disconnected from the compositor");
                break;
            }
        }
        else
            capture.cancelRead();

        if (fds[1].revents & POLLIN)
            stopping = true;

        if (fds[3].revents & POLLIN)
        {
            uint64_t n;
            [[maybe_unused]] auto r { read(timer, &n, sizeof(n)) };
            timerArmed = false;
        }

        if (fds[2].revents & POLLIN)
        {
            for (const auto &done : worker.take())
            {
                done.buffer->busy = false;

                if (done.ok && !confirmed)
                {
                    confirmed = true;
                    std::printf("encoder: %s\n", candidates[current]->name().c_str());
                    std::fflush(stdout);
                }
                else if (!done.ok && !confirmed)
                {
                    // Try the next one (a new session: its first frame is complete)
                    Log("{} can't encode the frames", candidates[current]->name());
                    lastPtsUs = -1;
                    sent = 0;
                    worker.m_frames = 0;
                    worker.setEncoder(nullptr);
                    candidates[current].reset();

                    if (!pickEncoder(current + 1))
                    {
                        Log("no encoder works");
                        stopping = true;
                    }
                    break;
                }
                else if (!done.ok)
                {
                    Log("encoding failed, the recording ends here");
                    stopping = true;
                }
            }
        }

        if (endUs && NowUs() >= endUs)
            stopping = true;

        requestNext();
    }

    // The last frame lasts until now
    const int64_t stopUs { NowUs() - startUs };
    capture.cancel();
    worker.drain();

    if (confirmed)
        candidates[current]->flush([&](AVCodecContext *c, AVPacket *p){ return worker.packet(c, p); });

    const bool ok { muxer.finish(stopUs) };
    capture.freeBuffers();
    close(timer);
    close(signalFd);

    if (!ok)
    {
        Log("nothing was recorded");
        std::remove(config.file.c_str());
        return 1;
    }

    Debug("{} frames, {:.1f} s", worker.m_frames.load(), stopUs / 1e6);
    return 0;
}
