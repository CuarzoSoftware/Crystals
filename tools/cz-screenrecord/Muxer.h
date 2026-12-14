#ifndef CZ_SCREENRECORD_MUXER_H
#define CZ_SCREENRECORD_MUXER_H

#include "Common.h"
#include <atomic>
#include <mutex>
#include <thread>

struct AVCodecContext;
struct AVFormatContext;
struct AVPacket;
struct AVStream;

namespace Rec
{
    /**
     * @brief The movie: a QuickTime file (H.264, AAC), and the microphone if asked.
     *
     * Its header is written with the first video packet (so an encoder that fails on its first
     * frame leaves nothing behind). The microphone (the default PulseAudio/PipeWire source) is
     * read and encoded in a thread of its own; its packets wait for the header.
     */
    class Muxer
    {
    public:
        Muxer(const Config &config) noexcept;
        ~Muxer() noexcept;

        /// Opens the microphone (its time 0 is @p startUs, see NowUs()). False if it can't.
        bool startAudio(int64_t startUs) noexcept;

        /// A packet of @p codec (in its time base): the first one writes the header.
        bool writeVideo(AVCodecContext *codec, AVPacket *packet) noexcept;

        /// Stops the microphone and finishes the file, the last frame shown until @p endUs (from
        /// the start, see startAudio()). False if nothing was written.
        bool finish(int64_t endUs) noexcept;

        bool started() const noexcept { return m_headerWritten; }

    private:
        bool writeHeader(AVCodecContext *codec) noexcept;
        void audioLoop() noexcept;
        bool writeAudio(AVPacket *packet) noexcept; // Locked
        bool writeLastVideo(int64_t nextPts) noexcept; // Locked

        Config m_config;
        std::mutex m_mutex;
        AVFormatContext *m_fmt { nullptr };
        AVStream *m_video { nullptr };
        AVStream *m_audio { nullptr };
        bool m_headerWritten { false };
        bool m_failed { false };
        std::vector<AVPacket*> m_pendingAudio;

        // Each video packet is written once the next one comes (its duration is known then)
        AVPacket *m_lastVideo { nullptr };
        AVCodecContext *m_videoCodec { nullptr };

        // Microphone
        AVFormatContext *m_audioIn { nullptr };
        AVCodecContext *m_audioDec { nullptr };
        AVCodecContext *m_audioEnc { nullptr };
        std::thread m_audioThread;
        std::atomic<bool> m_audioStop { false };
        int64_t m_startUs { 0 };
    };
}

#endif // CZ_SCREENRECORD_MUXER_H
