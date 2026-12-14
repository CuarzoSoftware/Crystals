#ifndef CZ_SCREENRECORD_ENCODERS_H
#define CZ_SCREENRECORD_ENCODERS_H

#include "Common.h"
#include <functional>
#include <memory>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace Rec
{
    /**
     * @brief Encodes the captured buffers (H.264).
     *
     * The compositor copies (only what changed of) the screen into a few buffers allocated by the
     * recorder on its GPU; an encoder reads them where they are:
     *
     * - VaapiEncoder: on the GPU's own video engine, zero copy (VA-API imports the buffer).
     * - NvencEncoder: on an NVIDIA GPU (the same one, or another one reading the buffer through
     *   PCIe): EGL imports it, a draw crops it, CUDA hands it to NVENC.
     * - CpuEncoder: maps the (linear) buffer, converts and encodes it on the CPU (x264).
     *
     * Candidates() lists those that may work, the most efficient first; each one is really tried
     * (opened, its buffers imported, the first frame encoded) before the next one is.
     *
     * Every call comes from one thread at a time (the encoding thread once recording).
     */
    class Encoder
    {
    public:
        using PacketFn = std::function<bool(AVCodecContext *codec, AVPacket *packet)>;

        virtual ~Encoder() = default;

        /// e.g. "NVENC (NVIDIA RTX 2000 Ada, from another GPU)"
        virtual std::string name() const noexcept = 0;

        /// Opens it for @p setup (the encoder, the device). False if unavailable.
        virtual bool open(const Setup &setup) noexcept = 0;

        /// shm buffers instead of dma-bufs (the compositor reads the pixels: last resort)
        virtual bool wantsShm() const noexcept { return false; }

        /// Of setup.modifiers, the ones its buffers may have, best first (none: it can't read any)
        virtual std::vector<uint64_t> modifiers(const Setup &setup) noexcept = 0;

        /// Prepares to read @p buffer (allocated with one of modifiers()). False if it can't.
        virtual bool import(Buffer &buffer) noexcept = 0;

        /**
         * Encodes @p buffer (complete, all of it is up to date) shown at @p ptsUs (from the
         * recording's start). Returns once the buffer was read (it may be filled again); packets
         * go to @p out, maybe later (encoders keep a few frames).
         */
        virtual bool encode(Buffer &buffer, int64_t ptsUs, const PacketFn &out) noexcept = 0;

        /// Drains the encoder
        virtual void flush(const PacketFn &out) noexcept = 0;
    };

    // In order of preference, for config.encoder (auto, vaapi, nvenc or cpu)
    std::vector<std::unique_ptr<Encoder>> Candidates(const Config &config, const Setup &setup) noexcept;

    std::unique_ptr<Encoder> MakeVaapiEncoder(const std::string &renderNode) noexcept;
    std::unique_ptr<Encoder> MakeNvencEncoder() noexcept; // nullptr if built without nv-codec-headers
    std::unique_ptr<Encoder> MakeCpuEncoder(bool shm) noexcept; // shm: the compositor reads the pixels

    // Shared by the libav encoders
    namespace Av
    {
        constexpr int TimeBase { 90000 };

        // Sends @p frame (nullptr: flush) and passes the packets to @p out
        bool Send(AVCodecContext *codec, AVFrame *frame, const Encoder::PacketFn &out) noexcept;

        // An error's text
        std::string Error(int err) noexcept;

        // The pts of @p us in TimeBase
        int64_t Pts(int64_t us) noexcept;
    }
}

#endif // CZ_SCREENRECORD_ENCODERS_H
