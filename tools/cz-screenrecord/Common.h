#ifndef CZ_SCREENRECORD_COMMON_H
#define CZ_SCREENRECORD_COMMON_H

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <sys/types.h>
#include <vector>

struct gbm_bo;
struct wl_buffer;

namespace Rec
{
    struct Rect
    {
        int x { 0 }, y { 0 }, width { 0 }, height { 0 };

        bool empty() const noexcept { return width <= 0 || height <= 0; }
        int right() const noexcept { return x + width; }
        int bottom() const noexcept { return y + height; }

        // The smallest rect containing both
        Rect united(const Rect &o) const noexcept
        {
            if (empty()) return o;
            if (o.empty()) return *this;
            const int l { std::min(x, o.x) }, t { std::min(y, o.y) };
            return { l, t, std::max(right(), o.right()) - l, std::max(bottom(), o.bottom()) - t };
        }
    };

    struct Config
    {
        std::string output;        // wl_output name (empty: the first one)
        Rect crop;                 // In buffer pixels (empty: all of it)
        std::string file;
        int fps { 30 };            // 0: the screen's refresh rate (no limit)
        bool audio { false };
        bool cursor { true };
        double seconds { 0 };      // 0: until SIGINT/SIGTERM
        std::string encoder { "auto" }; // auto, vaapi, nvenc, cpu
        bool verbose { false };
    };

    // A buffer the compositor copies the screen into (a dma-buf on its GPU)
    struct Buffer
    {
        int index { 0 };
        gbm_bo *bo { nullptr };
        wl_buffer *wl { nullptr };
        int fd { -1 };
        uint32_t format { 0 };
        uint32_t stride { 0 }, offset { 0 };
        uint64_t modifier { 0 };
        int width { 0 }, height { 0 };

        // What it holds is stale there (changed since it was filled), sent as the frame's damage
        std::vector<Rect> stale;
        bool staleAll { true };

        // Mapped for the CPU encoder (linear)
        void *map { nullptr };
        size_t mapSize { 0 };

        bool busy { false }; // Being filled
    };

    // What encoders get to know about the capture
    struct Setup
    {
        dev_t device { 0 };          // The compositor's GPU (dma-buf device)
        std::string renderNode;      // Its render node (e.g. /dev/dri/renderD128)
        int width { 0 }, height { 0 }; // The buffers' size
        Rect crop;                   // What's recorded (even sized)
        int fps { 30 };              // Nominal (the movie's timestamps are the frames' own)
        uint32_t format { 0 };       // DRM fourcc of the buffers
        std::vector<uint64_t> modifiers; // The ones the compositor offers for it
    };

    extern bool Verbose;

    template<class... Args>
    void Log(std::format_string<Args...> fmt, Args &&...args) noexcept
    {
        std::fputs(("cz-screenrecord: " + std::format(fmt, std::forward<Args>(args)...) + "\n").c_str(), stderr);
    }

    template<class... Args>
    void Debug(std::format_string<Args...> fmt, Args &&...args) noexcept
    {
        if (Verbose)
            Log(fmt, std::forward<Args>(args)...);
    }

    // CLOCK_MONOTONIC, in microseconds
    int64_t NowUs() noexcept;

    // The render node of a DRM device (empty if none)
    std::string RenderNode(dev_t device) noexcept;

    // The PCI vendor of a DRM node (0x8086 Intel, 0x1002 AMD, 0x10de NVIDIA), 0 if unknown
    uint32_t Vendor(const std::string &node) noexcept;
}

#endif // CZ_SCREENRECORD_COMMON_H
