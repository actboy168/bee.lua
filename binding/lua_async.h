#pragma once

#include <cstdint>

struct lua_State;

namespace bee::async {
    class async;
}

namespace bee::lua_async {
    struct lua_async;

    // A native module can deliver OP_EVENT using a poll request, a native
    // completion or an async::event. The loop owns no module-specific state.
    class event_source {
        friend struct lua_async;

    public:
        event_source()                               = default;
        event_source(const event_source&)            = delete;
        event_source& operator=(const event_source&) = delete;
        virtual ~event_source();
        // 'self' is a new userdata. Its first uservalue holds the loop.
        async::async* bind(lua_State* L, int loop, int self, int token);
        void close(lua_State* L, int self);
        uint64_t id() const noexcept { return m_id; }
        bool ready = false;

    private:
        virtual void stop() noexcept = 0;
        lua_async* m_owner           = nullptr;
        uint64_t m_id                = 0;
    };
}
