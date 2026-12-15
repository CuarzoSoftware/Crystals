#include "Encoders.h"

#ifdef CZ_SCREENRECORD_NVENC

#include <cstring>
#include <dlfcn.h>
#include <drm_fourcc.h>

#define EGL_EGLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

// nv-codec-headers (CUDA is loaded at runtime). With the folder: its pkg-config file points at
// <prefix>/include upstream (Arch, Debian), at the folder itself on Fedora
#include <ffnvcodec/dynlink_cuda.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_cuda.h>
}

using namespace Rec;

namespace
{
    // CUDA's OpenGL interop (from libcuda, loaded at runtime)
    struct Cuda
    {
        using Resource = CUgraphicsResource;
        CUresult (*ctxPush)(CUcontext) {};
        CUresult (*ctxPop)(CUcontext*) {};
        CUresult (*registerImage)(Resource*, GLuint, GLenum, unsigned) {};
        CUresult (*unregister)(Resource) {};
        CUresult (*map)(unsigned, Resource*, CUstream) {};
        CUresult (*unmap)(unsigned, Resource*, CUstream) {};
        CUresult (*mappedArray)(CUarray*, Resource, unsigned, unsigned) {};
        CUresult (*memcpy2D)(const CUDA_MEMCPY2D*) {};
        CUresult (*init)(unsigned) {};
        CUresult (*deviceGet)(CUdevice*, int) {};
        CUresult (*primaryCtxSetFlags)(CUdevice, unsigned) {};

        bool load() noexcept
        {
            void *lib { dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL) };

            if (!lib)
                return false;

            const auto sym = [&](auto &fn, const char *name) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
                return fn != nullptr;
            };

            return sym(ctxPush, "cuCtxPushCurrent_v2") && sym(ctxPop, "cuCtxPopCurrent_v2") &&
                   sym(registerImage, "cuGraphicsGLRegisterImage") && sym(unregister, "cuGraphicsUnregisterResource") &&
                   sym(map, "cuGraphicsMapResources") && sym(unmap, "cuGraphicsUnmapResources") &&
                   sym(mappedArray, "cuGraphicsSubResourceGetMappedArray") && sym(memcpy2D, "cuMemcpy2D_v2") &&
                   sym(init, "cuInit") && sym(deviceGet, "cuDeviceGet") && sym(primaryCtxSetFlags, "cuDevicePrimaryCtxSetFlags_v2");
        }
    };

    constexpr unsigned CU_GRAPHICS_REGISTER_FLAGS_READ_ONLY_ { 1 };

    // The crop's quad (in the buffer, normalized): the dma-buf's first row is at v = 0
    constexpr const char *VertexShader { R"(
attribute vec2 pos;
uniform vec4 crop; // x, y, w, h (normalized)
varying vec2 uv;
void main()
{
    uv = crop.xy + (pos * 0.5 + 0.5) * crop.zw;
    gl_Position = vec4(pos, 0.0, 1.0);
})" };

    // BT.709, limited range (what the movie says it is)
    constexpr const char *LumaShader { R"(#extension GL_OES_EGL_image_external : require
precision highp float;
varying vec2 uv;
uniform samplerExternalOES tex;
void main()
{
    vec3 c = texture2D(tex, uv).rgb;
    gl_FragColor = vec4(16.0 / 255.0 + dot(c, vec3(0.2126, 0.7152, 0.0722)) * (219.0 / 255.0), 0.0, 0.0, 1.0);
})" };

    // Each chroma texel is the average of 2x2 pixels (sampled between them, filtered)
    constexpr const char *ChromaShader { R"(#extension GL_OES_EGL_image_external : require
precision highp float;
varying vec2 uv;
uniform samplerExternalOES tex;
void main()
{
    vec3 c = texture2D(tex, uv).rgb;
    float cb = 128.0 / 255.0 + dot(c, vec3(-0.1146, -0.3854, 0.5)) * (224.0 / 255.0);
    float cr = 128.0 / 255.0 + dot(c, vec3(0.5, -0.4542, -0.0458)) * (224.0 / 255.0);
    gl_FragColor = vec4(cb, cr, 0.0, 1.0);
})" };

    /*
     * NVENC: the NVIDIA GPU imports the buffers (dma-bufs from its own memory, or linear ones in
     * the other GPU's, read through PCIe), a draw crops them and converts them to NV12, CUDA
     * copies that into NVENC's input:
     *
     *   EGLImage (external) → draw (Y, UV textures) → CUDA (NV12 frame) → h264_nvenc
     */
    class NvencEncoder final : public Encoder
    {
    public:
        ~NvencEncoder() noexcept override
        {
            avcodec_free_context(&m_codec);

            if (m_ctx != EGL_NO_CONTEXT)
            {
                makeCurrent();

                if (m_cuCtx)
                {
                    m_cu.ctxPush(m_cuCtx);

                    for (auto &r : m_resources)
                        if (r)
                            m_cu.unregister(r);

                    CUcontext dummy;
                    m_cu.ctxPop(&dummy);
                }

                for (auto &b : m_imports)
                {
                    if (b.tex)
                        glDeleteTextures(1, &b.tex);

                    if (b.image != EGL_NO_IMAGE)
                        eglDestroyImage(m_dpy, b.image);
                }

                glDeleteTextures(2, m_planes);
                glDeleteFramebuffers(2, m_fbs);
                glDeleteProgram(m_programs[0]);
                glDeleteProgram(m_programs[1]);
                doneCurrent();
                eglDestroyContext(m_dpy, m_ctx);
            }

            av_buffer_unref(&m_frames);
            av_buffer_unref(&m_device);
        }

        std::string name() const noexcept override
        {
            return std::format("NVENC ({}{})", m_gpu, m_sameDevice ? "" : ", from another GPU");
        }

        bool open(const Setup &setup) noexcept override
        {
            m_setup = setup;

            if (!avcodec_find_encoder_by_name("h264_nvenc"))
                return false;

            if (!m_cu.load())
            {
                Debug("NVENC: no CUDA driver");
                return false;
            }

            if (!openEgl() || !openCuda() || !openGl() || !openCodec())
                return false;

            return true;
        }

        std::vector<uint64_t> modifiers(const Setup &setup) noexcept override
        {
            // What the NVIDIA GPU can import (any as an external texture)
            auto query { reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(eglGetProcAddress("eglQueryDmaBufModifiersEXT")) };
            std::vector<uint64_t> importable;

            if (query)
            {
                EGLint n { 0 };
                query(m_dpy, EGLint(setup.format), 0, nullptr, nullptr, &n);
                std::vector<EGLuint64KHR> mods(n);

                if (n > 0 && query(m_dpy, EGLint(setup.format), n, mods.data(), nullptr, &n))
                    importable.assign(mods.begin(), mods.begin() + n);
            }

            std::vector<uint64_t> list;

            for (const uint64_t mod : setup.modifiers)
                if (mod != DRM_FORMAT_MOD_LINEAR && std::ranges::find(importable, mod) != importable.end())
                    list.push_back(mod);

            // Linear: also from another GPU
            if (std::ranges::find(setup.modifiers, DRM_FORMAT_MOD_LINEAR) != setup.modifiers.end())
                list.push_back(DRM_FORMAT_MOD_LINEAR);

            return list;
        }

        bool import(Buffer &buffer) noexcept override
        {
            if (buffer.fd < 0)
                return false;

            const EGLAttrib attrs[] {
                EGL_WIDTH, buffer.width,
                EGL_HEIGHT, buffer.height,
                EGL_LINUX_DRM_FOURCC_EXT, EGLAttrib(buffer.format),
                EGL_DMA_BUF_PLANE0_FD_EXT, buffer.fd,
                EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLAttrib(buffer.offset),
                EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLAttrib(buffer.stride),
                EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLAttrib(buffer.modifier & 0xffffffff),
                EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLAttrib(buffer.modifier >> 32),
                EGL_NONE
            };

            if (!makeCurrent())
                return false;

            EGLImage image { eglCreateImage(m_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs) };

            if (image == EGL_NO_IMAGE)
            {
                Debug("NVENC: can't import the buffers (EGL error {:#x})", eglGetError());
                doneCurrent();
                return false;
            }

            GLuint tex;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_imageTarget(GL_TEXTURE_EXTERNAL_OES, image);
            const GLenum err { glGetError() };
            doneCurrent();

            if (err != GL_NO_ERROR)
            {
                Debug("NVENC: can't use the buffers (GL error {:#x})", err);
                eglDestroyImage(m_dpy, image);
                return false;
            }

            if (m_imports.size() <= size_t(buffer.index))
                m_imports.resize(buffer.index + 1);

            m_imports[buffer.index] = { image, tex };
            return true;
        }

        bool encode(Buffer &buffer, int64_t ptsUs, const PacketFn &out) noexcept override
        {
            if (size_t(buffer.index) >= m_imports.size() || !m_imports[buffer.index].tex || !makeCurrent())
                return false;

            // Converted on the NVIDIA GPU
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_imports[buffer.index].tex);

            for (int plane = 0; plane < 2; plane++)
            {
                glBindFramebuffer(GL_FRAMEBUFFER, m_fbs[plane]);
                glViewport(0, 0, m_setup.crop.width >> plane, m_setup.crop.height >> plane);
                glUseProgram(m_programs[plane]);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }

            // Copied into NVENC's input (mapping waits for the draws: the buffer was read)
            AVFrame *frame { av_frame_alloc() };
            bool ok { av_hwframe_get_buffer(m_frames, frame, 0) >= 0 };

            if (ok)
            {
                m_cu.ctxPush(m_cuCtx);
                ok = m_cu.map(2, m_resources, nullptr) == CUDA_SUCCESS;

                if (ok)
                {
                    for (int plane = 0; plane < 2 && ok; plane++)
                    {
                        CUarray array {};
                        ok = m_cu.mappedArray(&array, m_resources[plane], 0, 0) == CUDA_SUCCESS;

                        CUDA_MEMCPY2D copy {};
                        copy.srcMemoryType = CU_MEMORYTYPE_ARRAY;
                        copy.srcArray = array;
                        copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
                        copy.dstDevice = CUdeviceptr(frame->data[plane]);
                        copy.dstPitch = size_t(frame->linesize[plane]);
                        copy.WidthInBytes = size_t(m_setup.crop.width); // Y: 1 byte, UV: 2 bytes * width / 2
                        copy.Height = size_t(m_setup.crop.height >> plane);
                        ok = ok && m_cu.memcpy2D(&copy) == CUDA_SUCCESS;
                    }

                    m_cu.unmap(2, m_resources, nullptr);
                }

                CUcontext dummy;
                m_cu.ctxPop(&dummy);
            }

            doneCurrent();

            if (!ok)
            {
                Log("NVENC: can't copy the frame");
                av_frame_free(&frame);
                return false;
            }

            frame->pts = Av::Pts(ptsUs);
            ok = Av::Send(m_codec, frame, out);
            av_frame_free(&frame);
            return ok;
        }

        void flush(const PacketFn &out) noexcept override
        {
            Av::Send(m_codec, nullptr, out);
        }

    private:
        bool openEgl() noexcept
        {
            auto queryDevices { reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(eglGetProcAddress("eglQueryDevicesEXT")) };
            auto queryString { reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(eglGetProcAddress("eglQueryDeviceStringEXT")) };
            auto queryAttrib { reinterpret_cast<PFNEGLQUERYDEVICEATTRIBEXTPROC>(eglGetProcAddress("eglQueryDeviceAttribEXT")) };
            m_imageTarget = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));

            if (!queryDevices || !queryString || !queryAttrib || !m_imageTarget)
                return false;

            EGLDeviceEXT devices[16];
            EGLint n { 0 };
            queryDevices(16, devices, &n);
            EGLDeviceEXT nvidia { EGL_NO_DEVICE_EXT };

            // The first NVIDIA GPU, or the capture one if it's NVIDIA
            for (EGLint i = 0; i < n; i++)
            {
                const char *exts { queryString(devices[i], EGL_EXTENSIONS) };

                if (!exts || !strstr(exts, "EGL_NV_device_cuda"))
                    continue;

                const char *node { strstr(exts, "EGL_EXT_device_drm_render_node") ? queryString(devices[i], EGL_DRM_RENDER_NODE_FILE_EXT) : nullptr };
                const bool same { node && m_setup.renderNode == node };

                if (nvidia == EGL_NO_DEVICE_EXT || same)
                {
                    nvidia = devices[i];
                    m_sameDevice = same;
                    EGLAttrib cuda { 0 };
                    queryAttrib(devices[i], EGL_CUDA_DEVICE_NV, &cuda);
                    m_cudaDevice = int(cuda);
                }
            }

            if (nvidia == EGL_NO_DEVICE_EXT)
            {
                Debug("NVENC: no NVIDIA GPU");
                return false;
            }

            m_dpy = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, nvidia, nullptr);

            if (m_dpy == EGL_NO_DISPLAY || !eglInitialize(m_dpy, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API))
                return false;

            const char *exts { eglQueryString(m_dpy, EGL_EXTENSIONS) };

            if (!exts || !strstr(exts, "EGL_EXT_image_dma_buf_import"))
            {
                Debug("NVENC: the NVIDIA GPU can't import dma-bufs");
                return false;
            }

            const EGLint attrs[] { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
            m_ctx = eglCreateContext(m_dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs);
            return m_ctx != EGL_NO_CONTEXT;
        }

        bool openCuda() noexcept
        {
            // Waits for the GPU sleeping (CUDA spins by default: a core busy while it copies)
            CUdevice dev;

            if (m_cu.init(0) == CUDA_SUCCESS && m_cu.deviceGet(&dev, m_cudaDevice) == CUDA_SUCCESS)
                m_cu.primaryCtxSetFlags(dev, 0x04 /* CU_CTX_SCHED_BLOCKING_SYNC */);

            const std::string device { std::to_string(m_cudaDevice) };
            AVDictionary *opts { nullptr };
            av_dict_set(&opts, "primary_ctx", "1", 0);
            const int err { av_hwdevice_ctx_create(&m_device, AV_HWDEVICE_TYPE_CUDA, device.c_str(), opts, 0) };
            av_dict_free(&opts);

            if (err < 0)
            {
                Debug("NVENC: no CUDA: {}", Av::Error(err));
                return false;
            }

            m_cuCtx = reinterpret_cast<AVCUDADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(m_device->data)->hwctx)->cuda_ctx;

            m_frames = av_hwframe_ctx_alloc(m_device);
            auto *frames { reinterpret_cast<AVHWFramesContext*>(m_frames->data) };
            frames->format = AV_PIX_FMT_CUDA;
            frames->sw_format = AV_PIX_FMT_NV12;
            frames->width = m_setup.crop.width;
            frames->height = m_setup.crop.height;
            frames->initial_pool_size = 0;
            return av_hwframe_ctx_init(m_frames) >= 0;
        }

        bool openGl() noexcept
        {
            if (!makeCurrent())
                return false;

            m_gpu = reinterpret_cast<const char*>(glGetString(GL_RENDERER));

            const auto compile = [](GLenum type, const char *src) {
                GLuint s { glCreateShader(type) };
                glShaderSource(s, 1, &src, nullptr);
                glCompileShader(s);
                GLint ok { 0 };
                glGetShaderiv(s, GL_COMPILE_STATUS, &ok);

                if (!ok)
                {
                    char log[1024] {};
                    glGetShaderInfoLog(s, sizeof(log), nullptr, log);
                    Debug("NVENC: shader: {}", log);
                }

                return s;
            };

            const GLuint vs { compile(GL_VERTEX_SHADER, VertexShader) };
            static constexpr GLfloat quad[] { -1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f };
            const float W ( m_setup.width ), H ( m_setup.height );
            const Rect &c { m_setup.crop };
            bool ok { true };

            for (int plane = 0; plane < 2; plane++)
            {
                const GLuint fs { compile(GL_FRAGMENT_SHADER, plane == 0 ? LumaShader : ChromaShader) };
                GLuint &p { m_programs[plane] };
                p = glCreateProgram();
                glAttachShader(p, vs);
                glAttachShader(p, fs);
                glBindAttribLocation(p, 0, "pos");
                glLinkProgram(p);
                glDeleteShader(fs);
                GLint linked { 0 };
                glGetProgramiv(p, GL_LINK_STATUS, &linked);
                ok = ok && linked;
                glUseProgram(p);
                glUniform4f(glGetUniformLocation(p, "crop"), c.x / W, c.y / H, c.width / W, c.height / H);
                glUniform1i(glGetUniformLocation(p, "tex"), 0);
            }

            glDeleteShader(vs);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
            glEnableVertexAttribArray(0);
            glDisable(GL_BLEND);

            // Y (R8) and UV (RG8, half size), registered with CUDA
            glGenTextures(2, m_planes);
            glGenFramebuffers(2, m_fbs);
            m_cu.ctxPush(m_cuCtx);

            for (int plane = 0; plane < 2 && ok; plane++)
            {
                glBindTexture(GL_TEXTURE_2D, m_planes[plane]);
                glTexStorage2D(GL_TEXTURE_2D, 1, plane == 0 ? GL_R8 : GL_RG8, c.width >> plane, c.height >> plane);
                glBindFramebuffer(GL_FRAMEBUFFER, m_fbs[plane]);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_planes[plane], 0);
                ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                     m_cu.registerImage(&m_resources[plane], m_planes[plane], GL_TEXTURE_2D, CU_GRAPHICS_REGISTER_FLAGS_READ_ONLY_) == CUDA_SUCCESS;
            }

            CUcontext dummy;
            m_cu.ctxPop(&dummy);
            doneCurrent();

            if (!ok)
                Debug("NVENC: can't share textures with CUDA");

            return ok;
        }

        bool openCodec() noexcept
        {
            const AVCodec *codec { avcodec_find_encoder_by_name("h264_nvenc") };
            m_codec = avcodec_alloc_context3(codec);
            m_codec->width = m_setup.crop.width;
            m_codec->height = m_setup.crop.height;
            m_codec->pix_fmt = AV_PIX_FMT_CUDA;
            m_codec->hw_frames_ctx = av_buffer_ref(m_frames);
            m_codec->time_base = { 1, Av::TimeBase };
            m_codec->framerate = { m_setup.fps, 1 };
            m_codec->gop_size = m_setup.fps * 10;
            m_codec->max_b_frames = 0;
            m_codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            m_codec->color_range = AVCOL_RANGE_MPEG;
            m_codec->colorspace = AVCOL_SPC_BT709;
            m_codec->color_primaries = AVCOL_PRI_BT709;
            m_codec->color_trc = AVCOL_TRC_BT709;

            AVDictionary *opts { nullptr };
            av_dict_set(&opts, "preset", "p4", 0);
            av_dict_set(&opts, "rc", "constqp", 0);
            av_dict_set(&opts, "qp", "23", 0);
            av_dict_set(&opts, "delay", "0", 0); // Packets right away
            const int err { avcodec_open2(m_codec, codec, &opts) };
            av_dict_free(&opts);

            if (err < 0)
            {
                Debug("NVENC: {}", Av::Error(err));
                return false;
            }

            return true;
        }

        bool makeCurrent() noexcept
        {
            return eglMakeCurrent(m_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, m_ctx);
        }

        void doneCurrent() noexcept
        {
            eglMakeCurrent(m_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }

        struct Import
        {
            EGLImage image { EGL_NO_IMAGE };
            GLuint tex { 0 };
        };

        Setup m_setup;
        Cuda m_cu;
        std::string m_gpu { "NVIDIA" };
        bool m_sameDevice { false };
        int m_cudaDevice { 0 };
        EGLDisplay m_dpy { EGL_NO_DISPLAY };
        EGLContext m_ctx { EGL_NO_CONTEXT };
        PFNGLEGLIMAGETARGETTEXTURE2DOESPROC m_imageTarget { nullptr };
        std::vector<Import> m_imports;
        GLuint m_programs[2] {}, m_planes[2] {}, m_fbs[2] {};
        Cuda::Resource m_resources[2] {};
        AVBufferRef *m_device { nullptr }, *m_frames { nullptr };
        CUcontext m_cuCtx { nullptr };
        AVCodecContext *m_codec { nullptr };
    };
}

std::unique_ptr<Encoder> Rec::MakeNvencEncoder() noexcept
{
    return std::make_unique<NvencEncoder>();
}

#else // Built without nv-codec-headers

std::unique_ptr<Rec::Encoder> Rec::MakeNvencEncoder() noexcept
{
    return nullptr;
}

#endif
