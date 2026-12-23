#pragma once

#include <cstddef>
#include <cstdint>

namespace bee::async {

    enum class async_status : uint8_t {
        success,
        close,
        error,
        cancel,
    };

    enum class async_op : uint8_t {
        read,
        write,
        accept,
        connect,
        file_read,
        file_write,
        fd_poll,
        event,    // persistent event notification
        timeout,  // internal: IORING_OP_TIMEOUT fallback, never surfaced to caller
    };

    class event;

    struct event_registration {
        event* source;
        uint64_t request_id;
    };

    struct io_completion {
        uint64_t request_id;
        async_status status;
        async_op op;
        size_t bytes_transferred;
        int error_code;
    };

}  // namespace bee::async
