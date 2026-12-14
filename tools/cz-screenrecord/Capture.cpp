#include "Capture.h"
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"

using namespace Rec;

// Past this many rects, a buffer's stale region is all of it (the copy is cheap, the requests aren't)
static constexpr size_t MaxStaleRects { 32 };

struct Rec::Listeners
{
    static void Global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
    {
        auto &c { *static_cast<Capture*>(data) };

        if (strcmp(interface, wl_output_interface.name) == 0)
        {
            auto *o { static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min<uint32_t>(version, 4))) };
            c.m_outputs.push_back({ o, {} });
            wl_output_add_listener(o, &OutputListener, &c);
        }
        else if (strcmp(interface, wl_shm_interface.name) == 0)
            c.m_shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
        else if (strcmp(interface, zwp_linux_dmabuf_v1_interface.name) == 0 && version >= 2)
            c.m_dmabuf = static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, std::min<uint32_t>(version, 3)));
        else if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0)
            c.m_sourceManager = static_cast<ext_output_image_capture_source_manager_v1*>(wl_registry_bind(registry, name, &ext_output_image_capture_source_manager_v1_interface, 1));
        else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0)
            c.m_captureManager = static_cast<ext_image_copy_capture_manager_v1*>(wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1));
    }

    static void GlobalRemove(void*, wl_registry*, uint32_t) {}
    static constexpr wl_registry_listener RegistryListener { Global, GlobalRemove };

    static void OutputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
    static void OutputMode(void *data, wl_output *output, uint32_t flags, int32_t, int32_t, int32_t refresh)
    {
        if (flags & WL_OUTPUT_MODE_CURRENT)
            for (auto &o : static_cast<Capture*>(data)->m_outputs)
                if (o.output == output)
                    o.refreshMhz = refresh;
    }
    static void OutputDone(void*, wl_output*) {}
    static void OutputScale(void*, wl_output*, int32_t) {}
    static void OutputName(void *data, wl_output *output, const char *name)
    {
        for (auto &o : static_cast<Capture*>(data)->m_outputs)
            if (o.output == output)
                o.name = name;
    }
    static void OutputDescription(void*, wl_output*, const char*) {}
    static constexpr wl_output_listener OutputListener { OutputGeometry, OutputMode, OutputDone, OutputScale, OutputName, OutputDescription };

    static void BufferSize(void *data, ext_image_copy_capture_session_v1*, uint32_t width, uint32_t height)
    {
        auto &c { static_cast<Capture*>(data)->m_constraints };
        c = {};
        c.width = int(width);
        c.height = int(height);
    }

    static void ShmFormat(void *data, ext_image_copy_capture_session_v1*, uint32_t format)
    {
        static_cast<Capture*>(data)->m_constraints.shmFormats.push_back(format);
    }

    static void DmabufDevice(void *data, ext_image_copy_capture_session_v1*, wl_array *device)
    {
        auto &c { static_cast<Capture*>(data)->m_constraints };

        if (device->size == sizeof(dev_t))
        {
            memcpy(&c.device, device->data, sizeof(dev_t));
            c.hasDevice = true;
        }
    }

    static void DmabufFormat(void *data, ext_image_copy_capture_session_v1*, uint32_t format, wl_array *modifiers)
    {
        auto &c { static_cast<Capture*>(data)->m_constraints };
        const auto *mods { static_cast<const uint64_t*>(modifiers->data) };

        for (size_t i = 0; i < modifiers->size / sizeof(uint64_t); i++)
            c.dmabufFormats.emplace_back(format, mods[i]);
    }

    static void Done(void *data, ext_image_copy_capture_session_v1*)
    {
        auto &cap { *static_cast<Capture*>(data) };

        // Sent again with another size: the output changed (e.g. its mode)
        if (cap.m_setup.width && (cap.m_constraints.width != cap.m_setup.width || cap.m_constraints.height != cap.m_setup.height))
            cap.m_constraintsChanged = true;

        cap.m_constraints.done = true;
    }

    static void Stopped(void *data, ext_image_copy_capture_session_v1*)
    {
        auto &c { *static_cast<Capture*>(data) };
        c.m_stopped = true;

        if (c.onStopped)
            c.onStopped();
    }

    static constexpr ext_image_copy_capture_session_v1_listener SessionListener { BufferSize, ShmFormat, DmabufDevice, DmabufFormat, Done, Stopped };

    static void FrameTransform(void*, ext_image_copy_capture_frame_v1*, uint32_t) {}

    static void FrameDamage(void *data, ext_image_copy_capture_frame_v1*, int32_t x, int32_t y, int32_t w, int32_t h)
    {
        static_cast<Capture*>(data)->m_frameDamage.push_back({ x, y, w, h });
    }

    static void FramePresentationTime(void *data, ext_image_copy_capture_frame_v1*, uint32_t secHi, uint32_t secLo, uint32_t nsec)
    {
        const int64_t sec { int64_t((uint64_t(secHi) << 32) | secLo) };
        static_cast<Capture*>(data)->m_frameTimeUs = sec * 1000000 + nsec / 1000;
    }

    static void FrameReady(void *data, ext_image_copy_capture_frame_v1*)
    {
        auto &c { *static_cast<Capture*>(data) };
        Buffer *buffer { c.m_frameBuffer };
        ext_image_copy_capture_frame_v1_destroy(c.m_frame);
        c.m_frame = nullptr;
        c.m_frameBuffer = nullptr;

        if (!buffer)
            return;

        // This buffer is up to date, the others missed what changed
        buffer->stale.clear();
        buffer->staleAll = false;

        for (auto &b : c.m_buffers)
        {
            if (b.get() == buffer || b->staleAll)
                continue;

            b->stale.insert(b->stale.end(), c.m_frameDamage.begin(), c.m_frameDamage.end());

            if (b->stale.size() > MaxStaleRects)
            {
                b->stale.clear();
                b->staleAll = true;
            }
        }

        const int64_t time { c.m_frameTimeUs ? c.m_frameTimeUs : NowUs() };

        if (c.onReady)
            c.onReady(*buffer, time);
    }

    static void FrameFailed(void *data, ext_image_copy_capture_frame_v1*, uint32_t reason)
    {
        auto &c { *static_cast<Capture*>(data) };
        Buffer *buffer { c.m_frameBuffer };
        ext_image_copy_capture_frame_v1_destroy(c.m_frame);
        c.m_frame = nullptr;
        c.m_frameBuffer = nullptr;

        if (!buffer)
            return;

        buffer->busy = false;
        buffer->staleAll = true;
        Debug("frame failed ({})", reason);

        if (c.onFailed)
            c.onFailed(*buffer, reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN);
    }

    static constexpr ext_image_copy_capture_frame_v1_listener FrameListener { FrameTransform, FrameDamage, FramePresentationTime, FrameReady, FrameFailed };
};

int64_t Rec::NowUs() noexcept
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

Capture::~Capture() noexcept
{
    cancel();
    freeBuffers();
    destroySession();

    if (m_gbm)
        gbm_device_destroy(m_gbm);

    if (m_gbmFd >= 0)
        close(m_gbmFd);

    if (m_display)
        wl_display_disconnect(m_display);
}

bool Capture::connect(const Config &config) noexcept
{
    m_config = config;
    m_display = wl_display_connect(nullptr);

    if (!m_display)
    {
        Log("can't connect to the compositor");
        return false;
    }

    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &Listeners::RegistryListener, this);
    wl_display_roundtrip(m_display);
    wl_display_roundtrip(m_display); // Output names

    if (!m_sourceManager || !m_captureManager)
    {
        Log("the compositor doesn't let clients capture the screen (ext-image-copy-capture-v1)");
        return false;
    }

    wl_output *output { nullptr };
    int refreshMhz { 0 };

    for (const auto &o : m_outputs)
        if (config.output.empty() || o.name == config.output)
        {
            output = o.output;
            refreshMhz = o.refreshMhz;
            break;
        }

    if (!output)
    {
        Log("no output {}", config.output);
        return false;
    }

    m_source = ext_output_image_capture_source_manager_v1_create_source(m_sourceManager, output);

    if (!createSession())
        return false;

    const Constraints &c { m_constraints };
    const bool xrgb { std::ranges::any_of(c.dmabufFormats, [](auto &f){ return f.first == DRM_FORMAT_XRGB8888; }) ||
                      std::ranges::find(c.shmFormats, WL_SHM_FORMAT_XRGB8888) != c.shmFormats.end() };

    m_setup.width = c.width;
    m_setup.height = c.height;
    // Nominal (for the encoders): the limit, or the screen's refresh rate
    m_setup.fps = config.fps > 0 ? config.fps : refreshMhz > 0 ? std::max(1, (refreshMhz + 500) / 1000) : 60;
    m_setup.format = xrgb ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_ARGB8888;

    for (const auto &[format, modifier] : c.dmabufFormats)
        if (format == m_setup.format)
            m_setup.modifiers.push_back(modifier);

    if (c.hasDevice)
    {
        m_setup.device = c.device;
        m_setup.renderNode = RenderNode(c.device);
    }

    // What's recorded: even sized (for 4:2:0)
    Rect crop { config.crop.empty() ? Rect { 0, 0, c.width, c.height } : config.crop };
    crop.x = std::clamp(crop.x, 0, c.width - 2);
    crop.y = std::clamp(crop.y, 0, c.height - 2);
    crop.width = std::clamp(crop.width, 2, c.width - crop.x) & ~1;
    crop.height = std::clamp(crop.height, 2, c.height - crop.y) & ~1;
    m_setup.crop = crop;

    Debug("output {}x{}, recording {},{} {}x{}, GPU {}, {} modifiers", c.width, c.height, crop.x, crop.y, crop.width, crop.height,
          m_setup.renderNode.empty() ? "none" : m_setup.renderNode, m_setup.modifiers.size());

    if (!m_setup.renderNode.empty())
    {
        m_gbmFd = open(m_setup.renderNode.c_str(), O_RDWR | O_CLOEXEC);

        if (m_gbmFd >= 0)
            m_gbm = gbm_create_device(m_gbmFd);
    }

    return true;
}

bool Capture::createSession() noexcept
{
    destroySession();
    m_constraints = {};
    m_constraintsChanged = false;
    m_session = ext_image_copy_capture_manager_v1_create_session(m_captureManager, m_source,
        m_config.cursor ? EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS : 0);
    ext_image_copy_capture_session_v1_add_listener(m_session, &Listeners::SessionListener, this);

    while (!m_constraints.done && !m_stopped)
        if (wl_display_dispatch(m_display) < 0)
            return false;

    if (m_stopped || m_constraints.width <= 0 || m_constraints.height <= 0)
    {
        Log("the compositor refused to share the screen");
        return false;
    }

    return true;
}

void Capture::destroySession() noexcept
{
    if (m_session)
    {
        ext_image_copy_capture_session_v1_destroy(m_session);
        m_session = nullptr;
    }
}

int Capture::fd() const noexcept { return wl_display_get_fd(m_display); }
void Capture::flush() noexcept { wl_display_flush(m_display); }
bool Capture::prepareRead() noexcept
{
    while (wl_display_prepare_read(m_display) != 0)
        if (wl_display_dispatch_pending(m_display) < 0)
            return false;

    return true;
}
void Capture::cancelRead() noexcept { wl_display_cancel_read(m_display); }

bool Capture::dispatch() noexcept
{
    if (wl_display_read_events(m_display) < 0)
        return false;

    if (wl_display_dispatch_pending(m_display) < 0)
        return false;

    if (m_constraintsChanged)
    {
        Log("the screen changed its size");
        m_constraintsChanged = false;

        if (onStopped)
            onStopped();
    }

    return true;
}

void Capture::freeBuffers() noexcept
{
    cancel();

    for (auto &b : m_buffers)
    {
        if (b->wl)
            wl_buffer_destroy(b->wl);

        if (b->map)
            munmap(b->map, b->mapSize);

        if (b->fd >= 0)
            close(b->fd);

        if (b->bo)
            gbm_bo_destroy(b->bo);
    }

    m_buffers.clear();
}

bool Capture::allocate(const std::vector<uint64_t> &modifiers, bool shm, int count) noexcept
{
    freeBuffers();

    // A new session: its first frame is complete
    if (m_sessionUsed)
    {
        m_sessionUsed = false;

        if (!createSession())
            return false;
    }

    for (int i = 0; i < count; i++)
    {
        auto b { std::make_unique<Buffer>() };
        b->index = i;
        b->width = m_setup.width;
        b->height = m_setup.height;
        b->format = m_setup.format;

        if (shm)
        {
            const uint32_t wlFormat { m_setup.format == DRM_FORMAT_XRGB8888 ? WL_SHM_FORMAT_XRGB8888 : WL_SHM_FORMAT_ARGB8888 };

            if (!m_shm || std::ranges::find(m_constraints.shmFormats, wlFormat) == m_constraints.shmFormats.end())
                return false;

            b->stride = uint32_t(b->width) * 4;
            b->mapSize = size_t(b->stride) * b->height;
            const int fd { memfd_create("cz-screenrecord", MFD_CLOEXEC) };

            if (fd < 0 || ftruncate(fd, off_t(b->mapSize)) < 0)
            {
                if (fd >= 0) close(fd);
                return false;
            }

            b->map = mmap(nullptr, b->mapSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);

            if (b->map == MAP_FAILED)
            {
                b->map = nullptr;
                close(fd);
                return false;
            }

            auto *pool { wl_shm_create_pool(m_shm, fd, int32_t(b->mapSize)) };
            b->wl = wl_shm_pool_create_buffer(pool, 0, b->width, b->height, int32_t(b->stride), wlFormat);
            wl_shm_pool_destroy(pool);
            close(fd);
            b->modifier = DRM_FORMAT_MOD_LINEAR;
            m_buffers.push_back(std::move(b));
            continue;
        }

        if (!m_gbm || !m_dmabuf || modifiers.empty())
            return false;

        b->bo = gbm_bo_create_with_modifiers2(m_gbm, b->width, b->height, b->format, modifiers.data(), unsigned(modifiers.size()), GBM_BO_USE_RENDERING);

        if (!b->bo && modifiers == std::vector<uint64_t>{ DRM_FORMAT_MOD_LINEAR })
            b->bo = gbm_bo_create(m_gbm, b->width, b->height, b->format, GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR);

        if (!b->bo)
        {
            Debug("can't allocate the buffers");
            return false;
        }

        // One plane only (no compression planes: the encoders read the pixels)
        if (gbm_bo_get_plane_count(b->bo) != 1)
        {
            m_buffers.push_back(std::move(b));
            return false;
        }

        b->modifier = gbm_bo_get_modifier(b->bo);
        b->stride = gbm_bo_get_stride_for_plane(b->bo, 0);
        b->offset = gbm_bo_get_offset(b->bo, 0);
        b->fd = gbm_bo_get_fd_for_plane(b->bo, 0);

        if (b->fd < 0)
        {
            m_buffers.push_back(std::move(b));
            return false;
        }

        auto *params { zwp_linux_dmabuf_v1_create_params(m_dmabuf) };
        zwp_linux_buffer_params_v1_add(params, b->fd, 0, b->offset, b->stride, uint32_t(b->modifier >> 32), uint32_t(b->modifier & 0xffffffff));
        b->wl = zwp_linux_buffer_params_v1_create_immed(params, b->width, b->height, b->format, 0);
        zwp_linux_buffer_params_v1_destroy(params);
        m_buffers.push_back(std::move(b));
    }

    if (!m_buffers.empty())
        Debug("{} {} buffers, modifier {:#x}, stride {}", m_buffers.size(), shm ? "shm" : "dma-buf",
              m_buffers[0]->modifier, m_buffers[0]->stride);

    wl_display_flush(m_display);
    return true;
}

bool Capture::request(Buffer &buffer) noexcept
{
    if (m_frame || !m_session || m_stopped)
        return false;

    m_sessionUsed = true;
    m_frameBuffer = &buffer;
    m_frameDamage.clear();
    m_frameTimeUs = 0;
    buffer.busy = true;

    m_frame = ext_image_copy_capture_session_v1_create_frame(m_session);
    ext_image_copy_capture_frame_v1_add_listener(m_frame, &Listeners::FrameListener, this);
    ext_image_copy_capture_frame_v1_attach_buffer(m_frame, buffer.wl);

    if (buffer.staleAll)
        ext_image_copy_capture_frame_v1_damage_buffer(m_frame, 0, 0, buffer.width, buffer.height);
    else
        for (const auto &r : buffer.stale)
            ext_image_copy_capture_frame_v1_damage_buffer(m_frame, r.x, r.y, r.width, r.height);

    ext_image_copy_capture_frame_v1_capture(m_frame);
    wl_display_flush(m_display);
    return true;
}

void Capture::cancel() noexcept
{
    if (!m_frame)
        return;

    ext_image_copy_capture_frame_v1_destroy(m_frame);
    m_frame = nullptr;

    if (m_frameBuffer)
    {
        // Maybe partly written
        m_frameBuffer->busy = false;
        m_frameBuffer->staleAll = true;
        m_frameBuffer = nullptr;
    }

    wl_display_flush(m_display);
}
