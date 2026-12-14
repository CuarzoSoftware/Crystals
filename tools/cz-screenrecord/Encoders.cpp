#include "Encoders.h"
#include <cstring>
#include <filesystem>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
}

using namespace Rec;

static std::vector<std::string> RenderNodes() noexcept
{
    std::vector<std::string> nodes;

    for (int i = 128; i < 192; i++)
    {
        std::string node { std::format("/dev/dri/renderD{}", i) };
        std::error_code ec;

        if (std::filesystem::exists(node, ec))
            nodes.push_back(std::move(node));
    }

    return nodes;
}

std::vector<std::unique_ptr<Encoder>> Rec::Candidates(const Config &config, const Setup &setup) noexcept
{
    std::vector<std::unique_ptr<Encoder>> list;
    const bool any { config.encoder == "auto" };
    const bool captureIsNvidia { Vendor(setup.renderNode) == 0x10de };

    // 1. The capture GPU's own video engine: no copy at all
    if ((any || config.encoder == "vaapi") && !setup.renderNode.empty() && !captureIsNvidia)
        list.push_back(MakeVaapiEncoder(setup.renderNode));

    // 2. NVENC: the same GPU, or reading the buffers from another one (a draw on the NVIDIA GPU,
    //    the CPU does nothing)
    if (any || config.encoder == "nvenc")
        if (auto nvenc { MakeNvencEncoder() })
            list.push_back(std::move(nvenc));

    // 3. Another GPU's video engine (it reads linear buffers)
    if (any || config.encoder == "vaapi")
        for (const auto &node : RenderNodes())
            if (node != setup.renderNode && Vendor(node) != 0x10de)
                list.push_back(MakeVaapiEncoder(node));

    // 4. The CPU
    if (any || config.encoder == "cpu")
    {
        list.push_back(MakeCpuEncoder(false)); // Mapping the buffers
        list.push_back(MakeCpuEncoder(true));  // If they can't be mapped (shm)
    }

    return list;
}

bool Av::Send(AVCodecContext *codec, AVFrame *frame, const Encoder::PacketFn &out) noexcept
{
    int err { avcodec_send_frame(codec, frame) };

    if (err < 0 && err != AVERROR_EOF)
    {
        Log("encoding failed: {}", Error(err));
        return false;
    }

    AVPacket *packet { av_packet_alloc() };
    bool ok { true };

    while ((err = avcodec_receive_packet(codec, packet)) == 0)
    {
        if (!out(codec, packet))
            ok = false;

        av_packet_unref(packet);
    }

    av_packet_free(&packet);

    if (err != AVERROR(EAGAIN) && err != AVERROR_EOF)
    {
        Log("encoding failed: {}", Error(err));
        return false;
    }

    return ok;
}

std::string Av::Error(int err) noexcept
{
    char buf[AV_ERROR_MAX_STRING_SIZE] {};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

int64_t Av::Pts(int64_t us) noexcept
{
    return av_rescale(us, TimeBase, 1000000);
}
