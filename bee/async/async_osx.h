#pragma once

#include <bee/async/async_types.h>
#include <bee/async/event.h>
#include <bee/net/fd.h>
#include <bee/net/socket.h>
#include <bee/sys/file_handle.h>
#include <bee/utility/flatmap.h>
#include <bee/utility/span.h>
#include <dispatch/dispatch.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>

namespace bee::net {
    struct endpoint;
}

namespace bee::async {

    class async {
    public:
        async();
        ~async();

        bool associate(event& ev, uint64_t request_id);
        void cancel(event& ev) noexcept;
        bool submit_read(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id);
        bool submit_write(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id);
        bool submit_accept(net::fd_t listen_fd, uint64_t request_id);
        bool submit_connect(net::fd_t fd, const net::endpoint& ep, uint64_t request_id);
        bool submit_file_read(file_handle::value_type fd, void* buffer, size_t len, int64_t offset, uint64_t request_id);
        bool submit_file_write(file_handle::value_type fd, const void* buffer, size_t len, int64_t offset, uint64_t request_id);
        bool associate(net::fd_t fd);
        bool submit_poll(net::fd_t fd, uint64_t request_id);
        int poll(const span<io_completion>& completions);
        int wait(const span<io_completion>& completions, int timeout);
        void cancel(net::fd_t fd);
        void stop();

    private:
        bool complete_event(uintptr_t key, io_completion& out) noexcept;
        void close_events() noexcept;
        friend class event;
        bool register_event(uintptr_t& key) noexcept;
        void unregister_event(uintptr_t key) noexcept;
        bool post_event(uintptr_t key) noexcept;
        uintptr_t m_next_key = 0;
        flatmap<uintptr_t, event_registration> m_events;
        dispatch_queue_t m_queue;
        dispatch_semaphore_t m_signal;
        std::deque<io_completion> m_completions;  // only accessed on m_queue
        bool m_stopped;

        struct pending_op {
            dispatch_source_t source;
            io_completion result;
            bool cancelling = false;
        };
        // All accesses run on m_queue. Each source keeps its iterator until cancellation.
        std::multimap<net::fd_t, pending_op> m_pending;
        dispatch_group_t m_cancellations;
        void cancel_pending(pending_op& op);
        bool submit_fd(net::fd_t fd, uint64_t request_id, async_op op, bool (^perform)(io_completion&));

        // Enqueue a completion from the GCD queue thread.
        void enqueue_completion(const io_completion& c);

        // Drain completions into output span.
        int drain(const span<io_completion>& completions, bool waited);
    };

}  // namespace bee::async
