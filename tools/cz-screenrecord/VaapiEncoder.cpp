#include "Encoders.h"
#include <drm_fourcc.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/opt.h>
}

using namespace Rec;

namespace
{
    /*
     * VA-API: the buffers are imported as they are (DRM PRIME frames), converted to NV12 by the
     * GPU's video processor (which also crops them) and encoded by its video engine:
     *
     *   buffersrc (DRM PRIME) → hwmap (VA surface) → scale_vaapi (NV12) → h264_vaapi
     */
    class VaapiEncoder final : public Encoder
    {
    public:
        VaapiEncoder(const std::string &node) noexcept : m_node(node) {}

        ~VaapiEncoder() noexcept override
        {
            avcodec_free_context(&m_codec);
            avfilter_graph_free(&m_graph);
            av_buffer_unref(&m_drmFrames);
            av_buffer_unref(&m_drm);

            for (auto *d : m_descriptors)
                delete d;
        }

        std::string name() const noexcept override
        {
            return std::format("VA-API ({}{})", m_node, m_sameDevice ? "" : ", from another GPU");
        }

        bool open(const Setup &setup) noexcept override
        {
            m_setup = setup;
            m_sameDevice = m_node == setup.renderNode;

            int err { av_hwdevice_ctx_create(&m_drm, AV_HWDEVICE_TYPE_DRM, m_node.c_str(), nullptr, 0) };

            if (err < 0)
            {
                Debug("{}: {}", m_node, Av::Error(err));
                return false;
            }

            m_drmFrames = av_hwframe_ctx_alloc(m_drm);
            auto *frames { reinterpret_cast<AVHWFramesContext*>(m_drmFrames->data) };
            frames->format = AV_PIX_FMT_DRM_PRIME;
            frames->sw_format = setup.format == DRM_FORMAT_ARGB8888 ? AV_PIX_FMT_BGRA : AV_PIX_FMT_BGR0;
            frames->width = setup.width;
            frames->height = setup.height;

            if ((err = av_hwframe_ctx_init(m_drmFrames)) < 0)
            {
                Debug("{}: {}", m_node, Av::Error(err));
                return false;
            }

            if (!makeGraph())
                return false;

            // The encoder, on the frames the video processor makes
            const AVCodec *codec { avcodec_find_encoder_by_name("h264_vaapi") };

            if (!codec)
                return false;

            // Some GPUs only encode in low power mode (VDEnc), others only without it
            for (const char *lowPower : { "0", "1" })
            {
                m_codec = avcodec_alloc_context3(codec);
                m_codec->width = setup.crop.width;
                m_codec->height = setup.crop.height;
                m_codec->pix_fmt = AV_PIX_FMT_VAAPI;
                m_codec->hw_frames_ctx = av_buffer_ref(av_buffersink_get_hw_frames_ctx(m_sink));
                m_codec->time_base = { 1, Av::TimeBase };
                m_codec->framerate = { setup.fps, 1 };
                m_codec->gop_size = setup.fps * 10;
                m_codec->max_b_frames = 0;
                m_codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                m_codec->color_range = AVCOL_RANGE_MPEG;
                m_codec->colorspace = AVCOL_SPC_BT709;
                m_codec->color_primaries = AVCOL_PRI_BT709;
                m_codec->color_trc = AVCOL_TRC_BT709;

                AVDictionary *opts { nullptr };
                av_dict_set(&opts, "rc_mode", "CQP", 0);
                av_dict_set(&opts, "qp", "22", 0);
                av_dict_set(&opts, "low_power", lowPower, 0);
                err = avcodec_open2(m_codec, codec, &opts);
                av_dict_free(&opts);

                if (err >= 0)
                    return true;

                avcodec_free_context(&m_codec);
            }

            Debug("{}: can't encode H.264: {}", m_node, Av::Error(err));
            return false;
        }

        std::vector<uint64_t> modifiers(const Setup &setup) noexcept override
        {
            std::vector<uint64_t> list;

            for (const uint64_t mod : setup.modifiers)
            {
                bool ok { mod == DRM_FORMAT_MOD_LINEAR };

                // On its own GPU: tiled too (but not compressed, VA-API can't import that)
                if (m_sameDevice && !ok)
                {
                    if (fourcc_mod_is_vendor(mod, INTEL))
                        ok = mod == I915_FORMAT_MOD_X_TILED || mod == I915_FORMAT_MOD_Y_TILED
#ifdef I915_FORMAT_MOD_4_TILED
                            || mod == I915_FORMAT_MOD_4_TILED
#endif
                            ;
                    else if (fourcc_mod_is_vendor(mod, AMD))
                        ok = !AMD_FMT_MOD_GET(DCC, mod);
                }

                if (ok && mod != DRM_FORMAT_MOD_LINEAR)
                    list.push_back(mod);
            }

            // Linear last (the slowest to read, but anything can)
            if (std::ranges::find(setup.modifiers, DRM_FORMAT_MOD_LINEAR) != setup.modifiers.end())
                list.push_back(DRM_FORMAT_MOD_LINEAR);

            return list;
        }

        bool import(Buffer &buffer) noexcept override
        {
            if (buffer.fd < 0)
                return false;

            if (m_descriptors.size() <= size_t(buffer.index))
                m_descriptors.resize(buffer.index + 1, nullptr);

            auto *&d { m_descriptors[buffer.index] };

            if (!d)
                d = new AVDRMFrameDescriptor {};

            *d = {};
            d->nb_objects = 1;
            d->objects[0].fd = buffer.fd;
            d->objects[0].size = size_t(buffer.offset) + size_t(buffer.stride) * buffer.height;
            d->objects[0].format_modifier = buffer.modifier;
            d->nb_layers = 1;
            d->layers[0].format = buffer.format;
            d->layers[0].nb_planes = 1;
            d->layers[0].planes[0].object_index = 0;
            d->layers[0].planes[0].offset = buffer.offset;
            d->layers[0].planes[0].pitch = buffer.stride;

            // Imported for real once the first frame is encoded
            return true;
        }

        bool encode(Buffer &buffer, int64_t ptsUs, const PacketFn &out) noexcept override
        {
            if (size_t(buffer.index) >= m_descriptors.size() || !m_descriptors[buffer.index])
                return false;

            AVFrame *frame { av_frame_alloc() };
            frame->format = AV_PIX_FMT_DRM_PRIME;
            frame->width = buffer.width;
            frame->height = buffer.height;
            frame->data[0] = reinterpret_cast<uint8_t*>(m_descriptors[buffer.index]);
            frame->buf[0] = av_buffer_create(frame->data[0], sizeof(AVDRMFrameDescriptor), [](void*, uint8_t*){}, nullptr, 0);
            frame->hw_frames_ctx = av_buffer_ref(m_drmFrames);
            frame->pts = Av::Pts(ptsUs);

            // The video processor reads the crop
            const Rect &c { m_setup.crop };
            frame->crop_left = c.x;
            frame->crop_top = c.y;
            frame->crop_right = buffer.width - c.right();
            frame->crop_bottom = buffer.height - c.bottom();

            int err { av_buffersrc_add_frame(m_src, frame) };
            av_frame_free(&frame);

            if (err < 0)
            {
                Log("{}: can't process the frame: {}", m_node, Av::Error(err));
                return false;
            }

            return pull(out);
        }

        void flush(const PacketFn &out) noexcept override
        {
            [[maybe_unused]] const int err { av_buffersrc_add_frame(m_src, nullptr) };
            pull(out);
            Av::Send(m_codec, nullptr, out);
        }

    private:
        bool makeGraph() noexcept
        {
            m_graph = avfilter_graph_alloc();
            const AVFilter *bufferSrc { avfilter_get_by_name("buffer") };
            const AVFilter *bufferSink { avfilter_get_by_name("buffersink") };

            if (!bufferSrc || !bufferSink)
                return false;

            const std::string srcArgs { std::format("video_size={}x{}:pix_fmt={}:time_base=1/{}:frame_rate={}/1",
                m_setup.width, m_setup.height, int(AV_PIX_FMT_DRM_PRIME), Av::TimeBase, m_setup.fps) };

            if (avfilter_graph_create_filter(&m_src, bufferSrc, "in", srcArgs.c_str(), nullptr, m_graph) < 0 ||
                avfilter_graph_create_filter(&m_sink, bufferSink, "out", nullptr, nullptr, m_graph) < 0)
                return false;

            AVBufferSrcParameters *par { av_buffersrc_parameters_alloc() };
            par->hw_frames_ctx = m_drmFrames;
            const int err { av_buffersrc_parameters_set(m_src, par) };
            av_free(par);

            if (err < 0)
                return false;

            AVFilterInOut *outputs { avfilter_inout_alloc() }, *inputs { avfilter_inout_alloc() };
            outputs->name = av_strdup("in");
            outputs->filter_ctx = m_src;
            inputs->name = av_strdup("out");
            inputs->filter_ctx = m_sink;

            const std::string chain { std::format("hwmap=mode=read:derive_device=vaapi,scale_vaapi=w={}:h={}:format=nv12:out_range=tv",
                m_setup.crop.width, m_setup.crop.height) };

            int r { avfilter_graph_parse_ptr(m_graph, chain.c_str(), &inputs, &outputs, nullptr) };
            avfilter_inout_free(&inputs);
            avfilter_inout_free(&outputs);

            if (r >= 0)
                r = avfilter_graph_config(m_graph, nullptr);

            if (r < 0)
            {
                Debug("{}: can't convert the frames: {}", m_node, Av::Error(r));
                return false;
            }

            return true;
        }

        bool pull(const PacketFn &out) noexcept
        {
            AVFrame *frame { av_frame_alloc() };
            bool ok { true };
            int err;

            while ((err = av_buffersink_get_frame(m_sink, frame)) >= 0)
            {
                ok = Av::Send(m_codec, frame, out) && ok;
                av_frame_unref(frame);
            }

            av_frame_free(&frame);

            if (err != AVERROR(EAGAIN) && err != AVERROR_EOF)
            {
                Log("{}: can't process the frame: {}", m_node, Av::Error(err));
                return false;
            }

            return ok;
        }

        std::string m_node;
        Setup m_setup;
        bool m_sameDevice { false };
        AVBufferRef *m_drm { nullptr }, *m_drmFrames { nullptr };
        AVFilterGraph *m_graph { nullptr };
        AVFilterContext *m_src { nullptr }, *m_sink { nullptr };
        AVCodecContext *m_codec { nullptr };
        std::vector<AVDRMFrameDescriptor*> m_descriptors;
    };
}

std::unique_ptr<Encoder> Rec::MakeVaapiEncoder(const std::string &renderNode) noexcept
{
    return std::make_unique<VaapiEncoder>(renderNode);
}
