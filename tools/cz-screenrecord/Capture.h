#ifndef CZ_SCREENRECORD_CAPTURE_H
#define CZ_SCREENRECORD_CAPTURE_H

#include "Common.h"
#include <functional>
#include <memory>

struct wl_display;
struct wl_registry;
struct wl_output;
struct wl_shm;
struct gbm_device;
struct zwp_linux_dmabuf_v1;
struct ext_output_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_image_capture_source_v1;
struct ext_image_copy_capture_session_v1;
struct ext_image_copy_capture_frame_v1;

namespace Rec
{
    struct Listeners;

    /**
     * @brief The screen, through ext-image-copy-capture-v1.
     *
     * The compositor copies what changed of the screen into the buffer of each frame (plus what
     * the buffer missed since it was last filled, sent as its damage), once its GPU is done
     * replies `ready`. It only does when something changed: frames come at most every 1/fps s,
     * fewer while nothing moves.
     */
    class Capture
    {
    public:
        ~Capture() noexcept;

        /// Connects, waits for the output's session constraints. False if it can't record.
        bool connect(const Config &config) noexcept;

        const Setup &setup() const noexcept { return m_setup; }
        int fd() const noexcept;
        bool dispatch() noexcept;  // Reads and dispatches events (false: disconnected)
        void flush() noexcept;
        bool prepareRead() noexcept; // See wl_display_prepare_read()
        void cancelRead() noexcept;

        /**
         * (Re)creates @p count buffers with one of @p modifiers (shm if @p shm). Starts a new
         * session (its first frame is complete). False if they can't be allocated.
         */
        bool allocate(const std::vector<uint64_t> &modifiers, bool shm, int count) noexcept;
        void freeBuffers() noexcept;
        std::vector<std::unique_ptr<Buffer>> &buffers() noexcept { return m_buffers; }

        /// Asks for the next frame in @p buffer (one at a time)
        bool request(Buffer &buffer) noexcept;
        bool pending() const noexcept { return m_frame != nullptr; }
        void cancel() noexcept; // The pending frame

        // Events
        std::function<void(Buffer &buffer, int64_t timeUs)> onReady;
        std::function<void(Buffer &buffer, bool retry)> onFailed; // retry: just try again
        std::function<void()> onStopped; // The output is gone, or the compositor stopped it

    private:
        friend struct Listeners;
        bool createSession() noexcept;
        void destroySession() noexcept;

        struct Output { wl_output *output; std::string name; int refreshMhz { 0 }; };
        struct Constraints
        {
            int width { 0 }, height { 0 };
            dev_t device { 0 };
            bool hasDevice { false };
            std::vector<uint32_t> shmFormats;
            std::vector<std::pair<uint32_t, uint64_t>> dmabufFormats;
            bool done { false };
        };

        Config m_config;
        Setup m_setup;
        wl_display *m_display { nullptr };
        wl_registry *m_registry { nullptr };
        wl_shm *m_shm { nullptr };
        zwp_linux_dmabuf_v1 *m_dmabuf { nullptr };
        ext_output_image_capture_source_manager_v1 *m_sourceManager { nullptr };
        ext_image_copy_capture_manager_v1 *m_captureManager { nullptr };
        std::vector<Output> m_outputs;
        ext_image_capture_source_v1 *m_source { nullptr };
        ext_image_copy_capture_session_v1 *m_session { nullptr };
        Constraints m_constraints;
        bool m_constraintsChanged { false };
        bool m_stopped { false };
        bool m_sessionUsed { false }; // A frame was requested (the next one isn't complete)

        int m_gbmFd { -1 };
        gbm_device *m_gbm { nullptr };
        std::vector<std::unique_ptr<Buffer>> m_buffers;

        ext_image_copy_capture_frame_v1 *m_frame { nullptr };
        Buffer *m_frameBuffer { nullptr };
        std::vector<Rect> m_frameDamage;
        int64_t m_frameTimeUs { 0 };
    };
}

#endif // CZ_SCREENRECORD_CAPTURE_H
