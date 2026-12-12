#ifndef MAINQUEUE_H
#define MAINQUEUE_H

#include <functional>

/**
 * @brief Runs functions on the main thread, posted from any thread (e.g. a capture encoded in a
 *        worker thread is delivered to the clipboard or the floating thumbnail there).
 */
namespace MainQueue
{
    /// Main thread, before anything is posted (see Crystals' initialization).
    void Init() noexcept;
    void Clear() noexcept;

    /// Runs @p fn on the main thread soon (dropped if not initialized). Thread safe.
    void Post(std::function<void()> fn) noexcept;
}

#endif // MAINQUEUE_H
