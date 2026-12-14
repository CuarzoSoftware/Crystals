#include "Encoders.h"
#include <cstring>
#include <drm_fourcc.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

using namespace Rec;

namespace
{
    // Maps the (linear) buffers and encodes them on the CPU: the last resort
    class CpuEncoder final : public Encoder
    {
    public:
        CpuEncoder(bool shm) noexcept : m_shm(shm) {}

        ~CpuEncoder() noexcept override
        {
            avcodec_free_context(&m_codec);
            av_frame_free(&m_frame);
            av_frame_free(&m_src);
            sws_freeContext(m_sws);
        }

        std::string name() const noexcept override
        {
            return std::format("{} (CPU{})", m_codecName, m_shm ? ", read by the compositor" : "");
        }

        bool wantsShm() const noexcept override { return m_shm; }

        bool open(const Setup &setup) noexcept override
        {
            m_setup = setup;

            // The fastest that encodes well enough, then whatever there is
            for (const char *name : { "libx264", "libopenh264", "mpeg4" })
            {
                const AVCodec *codec { avcodec_find_encoder_by_name(name) };

                if (!codec)
                    continue;

                m_codec = avcodec_alloc_context3(codec);
                m_codec->width = setup.crop.width;
                m_codec->height = setup.crop.height;
                m_codec->pix_fmt = AV_PIX_FMT_YUV420P;
                m_codec->time_base = { 1, Av::TimeBase };
                m_codec->framerate = { setup.fps, 1 };
                m_codec->gop_size = setup.fps * 10;
                m_codec->max_b_frames = 0;
                m_codec->thread_count = 0; // All cores
                m_codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                m_codec->color_range = AVCOL_RANGE_MPEG;
                m_codec->colorspace = AVCOL_SPC_BT709;
                m_codec->color_primaries = AVCOL_PRI_BT709;
                m_codec->color_trc = AVCOL_TRC_BT709;

                AVDictionary *opts { nullptr };

                if (std::string_view(name) == "libx264")
                {
                    av_dict_set(&opts, "preset", "ultrafast", 0);
                    av_dict_set(&opts, "crf", "20", 0);
                }
                else if (std::string_view(name) == "mpeg4")
                    av_dict_set(&opts, "q", "3", 0);
                else
                    m_codec->bit_rate = int64_t(setup.crop.width) * setup.crop.height * 4;

                const int err { avcodec_open2(m_codec, codec, &opts) };
                av_dict_free(&opts);

                if (err >= 0)
                {
                    m_codecName = name;
                    break;
                }

                Debug("{}: {}", name, Av::Error(err));
                avcodec_free_context(&m_codec);
            }

            if (!m_codec)
                return false;

            const AVPixelFormat src { setup.format == DRM_FORMAT_ARGB8888 ? AV_PIX_FMT_BGRA : AV_PIX_FMT_BGR0 };
            m_sws = sws_alloc_context();
            av_opt_set_int(m_sws, "srcw", setup.crop.width, 0);
            av_opt_set_int(m_sws, "srch", setup.crop.height, 0);
            av_opt_set_int(m_sws, "src_format", src, 0);
            av_opt_set_int(m_sws, "dstw", setup.crop.width, 0);
            av_opt_set_int(m_sws, "dsth", setup.crop.height, 0);
            av_opt_set_int(m_sws, "dst_format", AV_PIX_FMT_YUV420P, 0);
            av_opt_set_int(m_sws, "sws_flags", SWS_FAST_BILINEAR, 0);
            av_opt_set_int(m_sws, "threads", 0, 0); // FFmpeg 7: sliced (all cores)

            if (sws_init_context(m_sws, nullptr, nullptr) < 0)
                return false;

            const int *bt709 { sws_getCoefficients(SWS_CS_ITU709) };
            sws_setColorspaceDetails(m_sws, bt709, 1, bt709, 0, 0, 1 << 16, 1 << 16);

            m_frame = av_frame_alloc();
            m_frame->format = AV_PIX_FMT_YUV420P;
            m_frame->width = setup.crop.width;
            m_frame->height = setup.crop.height;

            m_src = av_frame_alloc();
            m_src->format = src;
            m_src->width = setup.crop.width;
            m_src->height = setup.crop.height;
            return av_frame_get_buffer(m_frame, 0) >= 0;
        }

        std::vector<uint64_t> modifiers(const Setup &setup) noexcept override
        {
            if (m_shm || std::ranges::find(setup.modifiers, DRM_FORMAT_MOD_LINEAR) != setup.modifiers.end())
                return { DRM_FORMAT_MOD_LINEAR };

            return {};
        }

        bool import(Buffer &buffer) noexcept override
        {
            if (buffer.map)
                return true; // shm

            if (buffer.modifier != DRM_FORMAT_MOD_LINEAR)
                return false;

            buffer.mapSize = size_t(buffer.offset) + size_t(buffer.stride) * buffer.height;
            void *map { mmap(nullptr, buffer.mapSize, PROT_READ, MAP_SHARED, buffer.fd, 0) };

            if (map == MAP_FAILED)
            {
                Debug("can't map the buffers: {}", strerror(errno));
                buffer.mapSize = 0;
                return false;
            }

            buffer.map = map;
            return true;
        }

        bool encode(Buffer &buffer, int64_t ptsUs, const PacketFn &out) noexcept override
        {
            if (!buffer.map || av_frame_make_writable(m_frame) < 0)
                return false;

            const bool dmabuf { buffer.fd >= 0 && !m_shm };

            if (dmabuf)
            {
                dma_buf_sync sync { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
                ioctl(buffer.fd, DMA_BUF_IOCTL_SYNC, &sync);
            }

            const Rect &c { m_setup.crop };
            m_src->data[0] = static_cast<uint8_t*>(buffer.map) + buffer.offset + size_t(c.y) * buffer.stride + size_t(c.x) * 4;
            m_src->linesize[0] = int(buffer.stride);
            const int err { sws_scale_frame(m_sws, m_frame, m_src) };

            if (dmabuf)
            {
                dma_buf_sync sync { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
                ioctl(buffer.fd, DMA_BUF_IOCTL_SYNC, &sync);
            }

            if (err < 0)
            {
                Log("can't convert the frame: {}", Av::Error(err));
                return false;
            }

            m_frame->pts = Av::Pts(ptsUs);
            return Av::Send(m_codec, m_frame, out);
        }

        void flush(const PacketFn &out) noexcept override
        {
            Av::Send(m_codec, nullptr, out);
        }

    private:
        bool m_shm;
        Setup m_setup;
        std::string m_codecName;
        AVCodecContext *m_codec { nullptr };
        SwsContext *m_sws { nullptr };
        AVFrame *m_frame { nullptr }, *m_src { nullptr };
    };
}

std::unique_ptr<Encoder> Rec::MakeCpuEncoder(bool shm) noexcept
{
    return std::make_unique<CpuEncoder>(shm);
}
