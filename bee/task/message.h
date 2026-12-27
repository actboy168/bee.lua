#pragma once

#include <memory>

struct lua_State;

namespace bee::task {

    struct service_id {
        unsigned value;

        explicit operator bool() const noexcept {
            return value != 0;
        }
    };

    using session_t = unsigned int;

    enum class message_type {
        empty_response = 0,
        request        = 1,
        response       = 2,
        error          = 3,
    };

    // Serialized Lua values, if present, follow the header in the same allocation.
    struct message {
        struct deleter {
            void operator()(message *msg) const noexcept;
        };
        using ptr = std::unique_ptr<message, deleter>;

        static ptr pack(lua_State *L, int skip, service_id from, session_t session, message_type type);
        static ptr empty_response(service_id from, session_t session) noexcept;
        static ptr error(service_id from, session_t session, const char *text, int len);

        service_id from;
        session_t session;
        message_type type;
    };

    static_assert(sizeof(message) == 12);

}  // namespace bee::task
