#include "Muxer.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

using namespace Rec;

Muxer::Muxer(const Config &config) noexcept : m_config(config) {}

Muxer::~Muxer() noexcept
{
    m_audioStop = true;

    if (m_audioThread.joinable())
        m_audioThread.join();

    for (auto *p : m_pendingAudio)
        av_packet_free(&p);

    av_packet_free(&m_lastVideo);
    avcodec_free_context(&m_audioDec);
    avcodec_free_context(&m_audioEnc);

    if (m_audioIn)
        avformat_close_input(&m_audioIn);

    if (m_fmt)
    {
        if (m_fmt->pb)
            avio_closep(&m_fmt->pb);

        avformat_free_context(m_fmt);
    }
}

bool Muxer::startAudio(int64_t startUs) noexcept
{
    m_startUs = startUs;
    avdevice_register_all();

    const AVInputFormat *pulse { av_find_input_format("pulse") };

    if (!pulse)
    {
        Log("no microphone: FFmpeg was built without PulseAudio input");
        return false;
    }

    AVDictionary *opts { nullptr };
    av_dict_set(&opts, "fragment_size", "4096", 0); // Low latency: its timing is the movie's
    const int r { avformat_open_input(&m_audioIn, "default", pulse, &opts) };
    av_dict_free(&opts);

    if (r < 0 || avformat_find_stream_info(m_audioIn, nullptr) < 0 || m_audioIn->nb_streams < 1)
    {
        Log("can't open the microphone");
        return false;
    }

    const AVCodecParameters *par { m_audioIn->streams[0]->codecpar };
    const AVCodec *dec { avcodec_find_decoder(par->codec_id) };
    const AVCodec *enc { avcodec_find_encoder(AV_CODEC_ID_AAC) };

    if (!dec || !enc)
        return false;

    m_audioDec = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(m_audioDec, par);

    if (avcodec_open2(m_audioDec, dec, nullptr) < 0)
        return false;

    m_audioEnc = avcodec_alloc_context3(enc);
    m_audioEnc->sample_fmt = AV_SAMPLE_FMT_FLTP;
    m_audioEnc->sample_rate = m_audioDec->sample_rate;
    av_channel_layout_copy(&m_audioEnc->ch_layout, &m_audioDec->ch_layout);
    m_audioEnc->bit_rate = 160000;
    m_audioEnc->time_base = { 1, m_audioEnc->sample_rate };
    m_audioEnc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(m_audioEnc, enc, nullptr) < 0)
    {
        Log("can't open the AAC encoder");
        return false;
    }

    m_audioThread = std::thread([this]{ audioLoop(); });
    return true;
}

void Muxer::audioLoop() noexcept
{
    SwrContext *swr { nullptr };
    swr_alloc_set_opts2(&swr, &m_audioEnc->ch_layout, AV_SAMPLE_FMT_FLTP, m_audioEnc->sample_rate,
                        &m_audioDec->ch_layout, m_audioDec->sample_fmt, m_audioDec->sample_rate, 0, nullptr);

    if (!swr || swr_init(swr) < 0)
    {
        Log("can't convert the microphone's samples");
        swr_free(&swr);
        return;
    }

    AVAudioFifo *fifo { av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, m_audioEnc->ch_layout.nb_channels, m_audioEnc->frame_size * 4) };
    AVPacket *in { av_packet_alloc() }, *out { av_packet_alloc() };
    AVFrame *decoded { av_frame_alloc() }, *converted { av_frame_alloc() }, *frame { av_frame_alloc() };
    int64_t samples { -1 }; // Encoded so far, from the movie's start

    const auto encode = [&](AVFrame *f) {
        if (avcodec_send_frame(m_audioEnc, f) < 0)
            return;

        while (avcodec_receive_packet(m_audioEnc, out) == 0)
        {
            std::lock_guard lock { m_mutex };
            writeAudio(out);
        }
    };

    while (!m_audioStop)
    {
        if (av_read_frame(m_audioIn, in) < 0)
            break;

        // Where the first samples land in the movie (the time read, less what was buffered)
        if (samples < 0)
        {
            const int64_t at { NowUs() - m_startUs };
            samples = std::max<int64_t>(0, av_rescale(at, m_audioEnc->sample_rate, 1000000));
        }

        if (avcodec_send_packet(m_audioDec, in) == 0)
        {
            while (avcodec_receive_frame(m_audioDec, decoded) == 0)
            {
                av_frame_unref(converted);
                converted->format = AV_SAMPLE_FMT_FLTP;
                converted->sample_rate = m_audioEnc->sample_rate;
                av_channel_layout_copy(&converted->ch_layout, &m_audioEnc->ch_layout);
                converted->nb_samples = decoded->nb_samples;

                if (av_frame_get_buffer(converted, 0) < 0 || swr_convert_frame(swr, converted, decoded) < 0)
                    continue;

                av_audio_fifo_write(fifo, reinterpret_cast<void**>(converted->data), converted->nb_samples);

                while (av_audio_fifo_size(fifo) >= m_audioEnc->frame_size)
                {
                    av_frame_unref(frame);
                    frame->format = AV_SAMPLE_FMT_FLTP;
                    frame->sample_rate = m_audioEnc->sample_rate;
                    av_channel_layout_copy(&frame->ch_layout, &m_audioEnc->ch_layout);
                    frame->nb_samples = m_audioEnc->frame_size;

                    if (av_frame_get_buffer(frame, 0) < 0)
                        break;

                    av_audio_fifo_read(fifo, reinterpret_cast<void**>(frame->data), frame->nb_samples);
                    frame->pts = samples;
                    samples += frame->nb_samples;
                    encode(frame);
                }
            }
        }

        av_packet_unref(in);
    }

    encode(nullptr); // Flushed

    av_frame_free(&decoded);
    av_frame_free(&converted);
    av_frame_free(&frame);
    av_packet_free(&in);
    av_packet_free(&out);
    av_audio_fifo_free(fifo);
    swr_free(&swr);
}

bool Muxer::writeAudio(AVPacket *packet) noexcept
{
    if (!m_audio || m_failed)
        return false;

    if (!m_headerWritten)
    {
        m_pendingAudio.push_back(av_packet_clone(packet));
        return true;
    }

    AVPacket *p { av_packet_clone(packet) };
    av_packet_rescale_ts(p, m_audioEnc->time_base, m_audio->time_base);
    p->stream_index = m_audio->index;
    const bool ok { av_interleaved_write_frame(m_fmt, p) >= 0 };
    av_packet_free(&p);
    return ok;
}

bool Muxer::writeHeader(AVCodecContext *codec) noexcept
{
    if (avformat_alloc_output_context2(&m_fmt, nullptr, "mov", m_config.file.c_str()) < 0 || !m_fmt)
    {
        Log("can't create {}", m_config.file);
        return false;
    }

    m_video = avformat_new_stream(m_fmt, nullptr);
    avcodec_parameters_from_context(m_video->codecpar, codec);
    m_video->time_base = codec->time_base;
    m_video->avg_frame_rate = codec->framerate;

    if (m_audioEnc)
    {
        m_audio = avformat_new_stream(m_fmt, nullptr);
        avcodec_parameters_from_context(m_audio->codecpar, m_audioEnc);
        m_audio->time_base = m_audioEnc->time_base;
    }

    if (avio_open(&m_fmt->pb, m_config.file.c_str(), AVIO_FLAG_WRITE) < 0)
    {
        Log("can't write {}", m_config.file);
        return false;
    }

    AVDictionary *opts { nullptr };
    av_dict_set(&opts, "movflags", "+faststart", 0);
    const int r { avformat_write_header(m_fmt, &opts) };
    av_dict_free(&opts);

    if (r < 0)
    {
        Log("can't write the movie's header");
        return false;
    }

    m_headerWritten = true;

    for (auto *p : m_pendingAudio)
    {
        writeAudio(p);
        av_packet_free(&p);
    }

    m_pendingAudio.clear();
    return true;
}

bool Muxer::writeVideo(AVCodecContext *codec, AVPacket *packet) noexcept
{
    std::lock_guard lock { m_mutex };

    if (m_failed)
        return false;

    if (!m_headerWritten && !writeHeader(codec))
    {
        m_failed = true;
        return false;
    }

    m_videoCodec = codec;

    if (m_lastVideo && !writeLastVideo(packet->pts))
        return false;

    m_lastVideo = av_packet_clone(packet);
    return m_lastVideo != nullptr;
}

bool Muxer::writeLastVideo(int64_t nextPts) noexcept
{
    AVPacket *p { m_lastVideo };
    m_lastVideo = nullptr;
    p->duration = std::max<int64_t>(1, nextPts - p->pts);
    av_packet_rescale_ts(p, m_videoCodec->time_base, m_video->time_base);
    p->stream_index = m_video->index;
    const bool ok { av_interleaved_write_frame(m_fmt, p) >= 0 };
    av_packet_free(&p);

    if (!ok)
    {
        Log("can't write {}", m_config.file);
        m_failed = true;
    }

    return ok;
}

bool Muxer::finish(int64_t endUs) noexcept
{
    m_audioStop = true;

    if (m_audioThread.joinable())
        m_audioThread.join();

    std::lock_guard lock { m_mutex };

    if (!m_headerWritten)
        return false;

    if (m_lastVideo)
        writeLastVideo(av_rescale_q(endUs, { 1, 1000000 }, m_videoCodec->time_base));

    const bool ok { av_write_trailer(m_fmt) >= 0 };
    avio_closep(&m_fmt->pb);
    return ok && !m_failed;
}
