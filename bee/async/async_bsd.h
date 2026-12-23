#pragma once

#include <bee/async/async_types.h>
#include <bee/async/event.h>
#include <bee/net/fd.h>
#include <bee/net/socket.h>
#include <bee/sys/file_handle.h>
#include <bee/utility/dynarray.h>
#include <bee/utility/flatmap.h>
#include <bee/utility/span.h>
#include <sys/types.h>
#include <sys/event.h>

#if !defined(EVFILT_USER)
#    include <bee/net/event.h>
#    include <memory>
#endif

#include <cstddef>
#include <cstdint>
#include <deque>
#include <unordered_set>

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
        bool submit_poll(net::fd_t fd, uint64_t request_id);
        int poll(const span<io_completion>& completions);
        int wait(const span<io_completion>& completions, int timeout);
        void stop();
        void cancel(net::fd_t fd);

        struct pending_op {
            uint64_t request_id = 0;
            net::fd_t fd        = net::retired_fd;
            enum type_t : uint8_t {
                read,
                write,
                accept,
                connect,
                fd_poll,
            } type = read;
            dynarray<net::socket::iobuf> wv;  // used when type == write or read
        };

        static constexpr int kMaxEvents = 64;

    private:
        int drain(const span<io_completion>& completions, int timeout);
        bool complete_event(uintptr_t key, io_completion& out) noexcept;
        void close_events() noexcept;
        friend class event;
        bool register_event(uintptr_t& key) noexcept;
        void unregister_event(uintptr_t key) noexcept;
        bool post_event(uintptr_t key) noexcept;
        uintptr_t m_next_key = 0;
        flatmap<uintptr_t, event_registration> m_events;
#if !defined(EVFILT_USER)
        flatmap<net::fd_t, std::unique_ptr<net::event>> m_pipes;
#endif
        int m_kqfd;
        std::deque<io_completion> m_sync_completions;
        std::unordered_set<pending_op*> m_pending_ops;  // all registered but not yet fired ops

        bool kqueue_register(net::fd_t fd, int filter, pending_op* op);
    };

}  // namespace bee::async
