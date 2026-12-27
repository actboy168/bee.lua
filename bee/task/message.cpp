#include <bee/lua/serialization.h>
#include <bee/task/message.h>

#include <cstdlib>
#include <lua.hpp>
#include <new>

namespace bee::task {

    void
    message::deleter::operator()(message *msg) const noexcept {
        std::free(msg);
    }

    static message::ptr
    make_message(void *buffer, message header) noexcept {
        if (!buffer)
            return nullptr;
        return message::ptr { new (buffer) message(header) };
    }

    message::ptr
    message::pack(lua_State *L, int skip, service_id from, session_t session, message_type type) {
        if (type == message_type::response && lua_gettop(L) == skip)
            return empty_response(from, session);
        return make_message(serialization::pack(L, skip, sizeof(message)), { from, session, type });
    }

    message::ptr
    message::empty_response(service_id from, session_t session) noexcept {
        return make_message(std::malloc(sizeof(message)), { from, session, message_type::empty_response });
    }

    message::ptr
    message::error(service_id from, session_t session, const char *text, int len) {
        if (len < 0)
            return nullptr;
        return make_message(serialization::pack_string({ text, static_cast<size_t>(len) }, sizeof(message)), { from, session, message_type::error });
    }

}  // namespace bee::task
