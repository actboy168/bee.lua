#pragma once

#include <bee/task/mpsc_queue.h>
#include <bee/thread/simplethread.h>

#include <string_view>

namespace bee::task {

    class log_writer {
    public:
        log_writer() noexcept = default;
        ~log_writer() noexcept;

        log_writer(const log_writer &)            = delete;
        log_writer &operator=(const log_writer &) = delete;

        // Start the only consumer before publishing the queue to producers.
        bool start() noexcept;
        // Copies the bytes before returning. Writers never wait for stdout.
        bool try_push(std::string_view text) noexcept {
            return queue_.try_push(text);
        }

    private:
        void run() noexcept;

        bee::thread_handle thread_ = nullptr;
        mpsc_queue queue_;
    };

}  // namespace bee::task
