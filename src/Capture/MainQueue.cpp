#include <Capture/MainQueue.h>
#include <Core/CZEventSource.h>
#include <Core/Log.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <memory>
#include <mutex>
#include <vector>

using namespace CZ;

namespace
{
    std::mutex s_mutex;
    std::vector<std::function<void()>> s_queue;
    int s_fd { -1 };
    std::shared_ptr<CZEventSource> s_source;
}

void MainQueue::Init() noexcept
{
    if (s_source)
        return;

    const int fd { eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC) };

    if (fd < 0)
    {
        Log(CZError, CZLN, "MainQueue: eventfd failed");
        return;
    }

    s_source = CZEventSource::Make(fd, EPOLLIN, CZOwn::Own, [](int fd, UInt32, CZEventSource *) {
        eventfd_t value;
        eventfd_read(fd, &value);

        std::vector<std::function<void()>> queue;

        {
            std::lock_guard lock { s_mutex };
            queue.swap(s_queue);
        }

        for (auto &fn : queue)
            fn();
    });

    std::lock_guard lock { s_mutex };
    s_fd = fd;
}

void MainQueue::Clear() noexcept
{
    {
        std::lock_guard lock { s_mutex };
        s_fd = -1;
        s_queue.clear();
    }

    s_source.reset();
}

void MainQueue::Post(std::function<void()> fn) noexcept
{
    std::lock_guard lock { s_mutex };

    if (s_fd < 0)
        return;

    s_queue.push_back(std::move(fn));
    eventfd_write(s_fd, 1);
}
