#include "lua_async.h"

#include <bee/async/async.h>
#include <bee/async/read_buf.h>
#include <bee/async/write_buf.h>
#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/file.h>
#include <bee/lua/luabuf.h>
#include <bee/lua/luaref.h>
#include <bee/lua/module.h>
#include <bee/lua/udata.h>
#include <bee/net/endpoint.h>
#include <bee/net/socket.h>
#include <bee/nonstd/to_underlying.h>
#include <bee/sys/file_handle.h>
#include <bee/utility/dynarray.h>
#include <bee/utility/span.h>

#include <chrono>

namespace bee::lua_socket {
    net::fd_t& newfd(lua_State* L, net::fd_t fd);
    net::fd_t& checkfd(lua_State* L, int idx);
    net::endpoint& new_endpoint(lua_State* L);
    net::endpoint& to_endpoint(lua_State* L, int idx, net::endpoint& ep);
}

namespace bee::lua_async {

    // Lua poll requests use only the low 32 bits. io_uring keeps 56 bits.
    static constexpr uint64_t source_tag = uint64_t(1) << 55;

    struct lua_async {
        std::unique_ptr<async::async> handle;
        std::unique_ptr<flatmap<uint64_t, event_source*>> sources;
        luaref refs = nullptr;
        int i = 0;
        int n = 0;
        lua_Integer next_event = 0;
        dynarray<async::io_completion> completions;
        lua_async(size_t max_completions)
            : completions(max_completions) {}
        // A previous iterator can still contain notifications whose owners
        // have closed. Only mark a source ready when Lua consumes its event.
        bool available(bool deliver) {
            if (!sources) return i < n;
            while (i < n) {
                auto& c = completions[i];
                if ((c.op != async::async_op::fd_poll && c.op != async::async_op::event) || !(c.request_id & source_tag)) return true;
                if (auto* source = sources->find(c.request_id)) {
                    c.op = async::async_op::event;
                    if (deliver) (*source)->ready = true;
                    return true;
                }
                ++i;
            }
            return false;
        }
        void stop_sources() noexcept {
            if (!sources) return;
            for (auto [id, s] : *sources) {
                s->m_owner = nullptr;
                s->stop();
            }
            sources.reset();
        }
        ~lua_async() {
            stop_sources();
        }
    };

    // Both normal events and native sources keep their token in uservalue 2.
    static void push_events(lua_State* L, int idx) {
        if (lua_getiuservalue(L, idx, 2) != LUA_TNIL) return;
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setiuservalue(L, idx, 2);
    }

    event_source::~event_source() {
        if (m_owner) m_owner->sources->erase(m_id);
    }

    async::async* event_source::bind(lua_State* L, int loop, int self, int token) {
        loop     = lua_absindex(L, loop);
        self     = lua_absindex(L, self);
        token    = lua_absindex(L, token);
        auto& as = lua::checkudata<lua_async>(L, loop);
        if (as.completions.empty() || as.next_event >= static_cast<lua_Integer>(source_tag - 1)) return nullptr;
        if (!as.sources) as.sources = std::make_unique<flatmap<uint64_t, event_source*>>();
        m_id    = source_tag | static_cast<uint64_t>(++as.next_event);
        m_owner = &as;
        as.sources->insert(m_id, this);
        lua_pushvalue(L, loop);
        lua_setiuservalue(L, self, 1);
        push_events(L, loop);
        lua_createtable(L, 2, 0);
        lua_pushvalue(L, token);
        lua_rawseti(L, -2, 1);
        lua_pushvalue(L, self);
        lua_rawseti(L, -2, 2);
        lua_rawseti(L, -2, static_cast<lua_Integer>(m_id));
        lua_pop(L, 1);
        return as.handle.get();
    }

    void event_source::close(lua_State* L, int self) {
        self = lua_absindex(L, self);
        if (m_owner) {
            m_owner->sources->erase(m_id);
            m_owner = nullptr;
            stop();
            lua_getiuservalue(L, self, 1);
            lua_getiuservalue(L, -1, 2);
            lua_pushnil(L);
            lua_rawseti(L, -2, static_cast<lua_Integer>(m_id));
            lua_pop(L, 2);
        }
        lua_pushnil(L);
        lua_setiuservalue(L, self, 1);
    }

    static file_handle::value_type tofilefd(lua_State* L, int idx) {
        luaL_Stream* p = lua::tofile(L, idx);
        luaL_argcheck(L, p->closef && p->f, idx, "file is closed");
        return file_handle::from_file(p->f).value();
    }

    // ---- request_id packing ----
    // high 32 bits = buf_ref, low 32 bits = udata_ref

    static uint64_t make_request_id(int buf_ref, int udata_ref) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(buf_ref)) << 32)
             | static_cast<uint64_t>(static_cast<uint32_t>(udata_ref));
    }

    static int get_buf_ref(uint64_t id) {
        return static_cast<int>(static_cast<int32_t>(id >> 32));
    }

    static int get_udata_ref(uint64_t id) {
        return static_cast<int>(static_cast<int32_t>(id & 0xFFFFFFFF));
    }

    static void unref_buf(lua_async& as, int ref) {
        if (ref) luaref_unref(as.refs, ref);
    }

    struct file_request : lua::luabuf {
        using luabuf::luabuf;
        bool in_flight = false;

        void push_string(lua_State* L, size_t len) {
#if LUA_VERSION_NUM >= 505
            char* data = release(len);
            if (!data) luaL_error(L, "cannot resize file read buffer");
            lua_pushexternalstring(L, data, len, alloc, ud);
#else
            lua_pushlstring(L, buf, len);
            reset();
#endif
        }
    };

    static void bind_buffer(lua_State* L, int token_idx);

    // A buffer keeps its loop, handle and token alive. Only submitted buffers
    // are held by the loop, so idle buffers and their tokens can be collected.
    enum buffer_slot { loop = 1, handle, token, strings };
    static constexpr int pending_buffers = 3;  // uservalue of lua_async
    static constexpr int ref_thread = 4;

#if defined(_WIN32)
    // The module shares one weak socket -> loop table through each loop's
    // uservalue. A recycled socket handle is not the same socket userdata.
    static constexpr int socket_owners = 5;

    static void set_socket_owner(lua_State* L, int loop, int socket) {
        socket = lua_absindex(L, socket);
        lua_getiuservalue(L, loop, socket_owners);
        lua_pushvalue(L, socket);
        lua_pushvalue(L, loop);
        lua_rawset(L, -3);
        lua_pop(L, 1);
    }

    static bool owns_socket(lua_State* L, int loop, int socket) {
        loop   = lua_absindex(L, loop);
        socket = lua_absindex(L, socket);
        if (lua_getiuservalue(L, loop, socket_owners) == LUA_TNIL) {
            lua_pop(L, 1);
            return false;
        }
        lua_pushvalue(L, socket);
        lua_rawget(L, -2);
        const bool owned = lua_rawequal(L, -1, loop);
        lua_pop(L, 2);
        return owned;
    }
#endif

    static net::fd_t buffer_fd(lua_State* L, int idx) {
        lua_getiuservalue(L, idx, buffer_slot::handle);
        const auto fd = lua_socket::checkfd(L, -1);
        lua_pop(L, 1);
        return fd;
    }

    // The write buffer is on top. Keep the same request id until it drains.
    static bool finish_write(lua_State* L, lua_async& as, async::io_completion& c) {
        auto& wb = lua::toudata<async::write_buf>(L, -1);
        lua_getiuservalue(L, -1, buffer_slot::strings);
        auto unref = [L](int ref) { luaL_unref(L, -1, ref); };
        if (c.status == async::async_status::success) {
            wb.consume(c.bytes_transferred, unref);
            if (!wb.empty()) {
                const auto fd = buffer_fd(L, -2);
                if (fd == net::retired_fd) {
                    c.status = async::async_status::cancel;
                } else if (as.handle->submit_write(fd, wb.build_iov(), c.request_id)) {
                    return false;
                } else {
                    c.status     = async::async_status::error;
                    c.error_code = lua::last_net_error();
                }
            }
        }
        if (c.status != async::async_status::success) wb.clear(unref);
        lua_pop(L, 1);
        wb.in_flight        = false;
        c.bytes_transferred = 0;
        return true;
    }

    // udata_r is consumed (unref'd) by this call.
    static void push_udata(lua_State* L, lua_async& as, int udata_r) {
        if (udata_r) {
            luaref_get(as.refs, L, udata_r);
            luaref_unref(as.refs, udata_r);
        } else {
            lua_pushnil(L);
        }
    }

    // ---- completion iterator ----

    static int async_completions(lua_State* L) {
        auto& as = *(lua_async*)lua_touserdata(L, lua_upvalueindex(1));
    again:
        if (!as.available(true)) return 0;

        auto& c = as.completions[as.i++];
        if (c.op == async::async_op::event) {
            // A cancelled registration can still be in the current iterator.
            if (lua_getiuservalue(L, lua_upvalueindex(1), 2) == LUA_TNIL ||
                lua_rawgeti(L, -1, static_cast<lua_Integer>(c.request_id)) == LUA_TNIL) {
                lua_settop(L, 0);
                goto again;
            }
            lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.op)));
            lua_rawgeti(L, -2, 1);
            lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.status)));
            lua_pushinteger(L, 0);
            lua_pushinteger(L, 0);
            return 5;
        }
        if (c.op == async::async_op::read || c.op == async::async_op::write ||
            c.op == async::async_op::file_read || c.op == async::async_op::file_write) {
            const int id = static_cast<int>(c.request_id);
            lua_getiuservalue(L, lua_upvalueindex(1), pending_buffers);
            lua_rawgeti(L, -1, id);
            file_request* file = nullptr;
            if (c.op == async::async_op::read) {
                auto& rb = lua::toudata<async::read_buf>(L, -1);
                rb.in_flight = false;
                if (c.status == async::async_status::success) rb.commit(c.bytes_transferred);
            } else if (c.op == async::async_op::write) {
                if (!finish_write(L, as, c)) {
                    lua_settop(L, 0);
                    goto again;
                }
            } else {
                file = &lua::toudata<file_request>(L, -1);
                file->in_flight = false;
            }
            luaL_unref(L, -2, id);
            lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.op)));
            lua_getiuservalue(L, -2, buffer_slot::token);
            lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.status)));
            if (c.op == async::async_op::file_read && c.status == async::async_status::success) {
                file->push_string(L, c.bytes_transferred);
            } else {
                if (file) file->reset();
                lua_pushinteger(L, static_cast<lua_Integer>(c.bytes_transferred));
            }
            lua_pushinteger(L, static_cast<lua_Integer>(c.error_code));
            return 5;
        }

        int buf_r   = get_buf_ref(c.request_id);
        int udata_r = get_udata_ref(c.request_id);
        lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.op)));
        push_udata(L, as, udata_r);
        lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(c.status)));

        switch (c.op) {
        case async::async_op::accept:
            if (c.status == async::async_status::success) {
                lua_socket::newfd(L, static_cast<net::fd_t>(c.bytes_transferred));
#if defined(_WIN32)
                set_socket_owner(L, lua_upvalueindex(1), -1);
#endif
            } else {
                lua_pushinteger(L, 0);
            }
            break;
        case async::async_op::connect:
            unref_buf(as, buf_r);
            lua_pushinteger(L, static_cast<lua_Integer>(c.bytes_transferred));
            break;

        default:
            unref_buf(as, buf_r);
            lua_pushinteger(L, static_cast<lua_Integer>(c.bytes_transferred));
            break;
        }
        lua_pushinteger(L, static_cast<lua_Integer>(c.error_code));
        return 5;
    }

    // ---- fd helpers ----

    // Accept both socket userdata (from bee.socket) and light userdata (from channel:fd()).
    static net::fd_t checkfd_any(lua_State* L, int idx) {
        if (lua_type(L, idx) == LUA_TLIGHTUSERDATA) {
            return static_cast<net::fd_t>(reinterpret_cast<intptr_t>(lua_touserdata(L, idx)));
        }
        return lua_socket::checkfd(L, idx);
    }

    // Make a packed request_id and pin both values.
    static uint64_t pin(lua_State* L, lua_async& as, int buf_idx, int udata_idx) {
        lua_pushvalue(L, buf_idx);
        int buf_r = luaref_ref(as.refs, L);
        lua_pushvalue(L, udata_idx);
        int udata_r = luaref_ref(as.refs, L);
        return make_request_id(buf_r, udata_r);
    }

    // Make a packed request_id with no buffer (buf_ref=0).
    static uint64_t pin_udata(lua_State* L, lua_async& as, int udata_idx) {
        lua_pushvalue(L, udata_idx);
        int udata_r = luaref_ref(as.refs, L);
        return make_request_id(0, udata_r);
    }

    // Unref both refs from a packed id (used on submit failure).
    static void pin_release(lua_async& as, uint64_t id) {
        unref_buf(as, get_buf_ref(id));
        unref_buf(as, get_udata_ref(id));
    }

    static int async_submit_accept(lua_State* L) {
        auto& as     = lua::checkudata<lua_async>(L, 1);
        net::fd_t fd = lua_socket::checkfd(L, 2);
        luaL_checkany(L, 3);
#if defined(_WIN32)
        if (!owns_socket(L, 1, 2)) return lua::return_socket_error(L, "submit_accept", WSAEINVAL);
#endif
        uint64_t id = pin_udata(L, as, 3);
        if (!as.handle->submit_accept(fd, id)) {
            const int err = lua::last_net_error();
            pin_release(as, id);
            return lua::return_socket_error(L, "submit_accept", err);
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    static int async_submit_connect(lua_State* L) {
        auto& as     = lua::checkudata<lua_async>(L, 1);
        net::fd_t fd = lua_socket::checkfd(L, 2);
#if defined(_WIN32)
        if (!owns_socket(L, 1, 2)) return lua::return_socket_error(L, "submit_connect", WSAEINVAL);
#endif
        net::endpoint stack_ep;
        const net::endpoint* ep_ptr;
        int udata_idx;
        if (lua_type(L, 3) == LUA_TUSERDATA) {
            ep_ptr    = &lua_socket::to_endpoint(L, 3, stack_ep);
            udata_idx = 4;
            lua_pushvalue(L, 3);
        } else {
            auto name = lua::checkstrview(L, 3);
            auto port = lua::checkinteger<uint16_t>(L, 4);
            udata_idx = 5;
            auto& ep  = lua_socket::new_endpoint(L);
            if (!net::endpoint::ctor_hostname(ep, name, port))
                return lua::return_error(L, "invalid endpoint");
            ep_ptr = &ep;
        }
        luaL_checkany(L, udata_idx);
        uint64_t id = pin(L, as, lua_gettop(L), udata_idx);
        lua_pop(L, 1);
        if (!as.handle->submit_connect(fd, *ep_ptr, id)) {
            const int err = lua::last_net_error();
            pin_release(as, id);
            return lua::return_socket_error(L, "submit_connect", err);
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    static int async_submit_file_read(lua_State* L) {
        auto& as = lua::checkudata<lua_async>(L, 1);
        auto fd = tofilefd(L, 2);
        lua_Integer len = luaL_checkinteger(L, 3);
        lua_Integer offset = luaL_optinteger(L, 4, 0);
        luaL_checkany(L, 5);
        if (len <= 0) return luaL_error(L, "buffer size must be positive");
        if (static_cast<uint64_t>(len) >= SIZE_MAX) return luaL_error(L, "buffer size overflow");
        if (lua_getiuservalue(L, 1, pending_buffers) == LUA_TNIL)
            return lua::return_error(L, "async is stopped");
        void* ud;
        auto alloc = lua_getallocf(L, &ud);
        auto& req = lua::newudata<file_request>(L, alloc, ud, static_cast<size_t>(len));
        if (!req.buf) return luaL_error(L, "cannot allocate file read buffer");
        bind_buffer(L, 5);
        const int id = luaL_ref(L, -2);
        if (!as.handle->submit_file_read(fd, req.buf, static_cast<size_t>(len), static_cast<int64_t>(offset), id)) {
            const int err = lua::last_net_error();
            luaL_unref(L, -1, id);
            req.reset();
            return lua::return_net_error(L, "submit_file_read", err);
        }
        req.in_flight = true;
        lua_pushboolean(L, 1);
        return 1;
    }

    static int async_submit_file_write(lua_State* L) {
        auto& as = lua::checkudata<lua_async>(L, 1);
        auto fd = tofilefd(L, 2);
        size_t len = 0;
        const char* data = luaL_checklstring(L, 3, &len);
        lua_Integer offset = luaL_optinteger(L, 4, 0);
        luaL_checkany(L, 5);
        if (lua_getiuservalue(L, 1, pending_buffers) == LUA_TNIL)
            return lua::return_error(L, "async is stopped");
        auto& req = lua::newudata<file_request>(L);
        bind_buffer(L, 5);
        lua_pushvalue(L, 3);
        lua_setiuservalue(L, -2, buffer_slot::strings);
        const int id = luaL_ref(L, -2);
        if (!as.handle->submit_file_write(fd, data, len, static_cast<int64_t>(offset), id)) {
            const int err = lua::last_net_error();
            luaL_unref(L, -1, id);
            return lua::return_net_error(L, "submit_file_write", err);
        }
        req.in_flight = true;
        lua_pushboolean(L, 1);
        return 1;
    }

    // submit_poll(asfd, fd, udata)
    static int async_submit_poll(lua_State* L) {
        auto& as     = lua::checkudata<lua_async>(L, 1);
        net::fd_t fd = checkfd_any(L, 2);
        luaL_checkany(L, 3);
#if defined(_WIN32)
        if (!owns_socket(L, 1, 2)) return lua::return_socket_error(L, "submit_poll", WSAEINVAL);
#endif
        uint64_t id = pin_udata(L, as, 3);
        if (!as.handle->submit_poll(fd, id)) {
            const int err = lua::last_net_error();
            pin_release(as, id);
            return lua::return_socket_error(L, "submit_poll", err);
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    static int next_batch(lua_State* L, int timeout) {
        auto& as = lua::checkudata<lua_async>(L, 1);
        if (!as.completions.empty() && !as.available(false)) {
            using namespace std::chrono;
            const auto deadline = as.sources && timeout > 0 ? steady_clock::now() + milliseconds(timeout) : steady_clock::time_point {};
            for (;;) {
                as.i = 0;
                as.n = timeout == 0 ? as.handle->poll(as.completions) : as.handle->wait(as.completions, timeout);
                if (!as.sources || as.available(false) || as.n < 0 || (timeout == 0 && as.n == 0)) break;

                // The kernel can return only a cancellation acknowledgement.
                // Skip it without restarting the caller's timeout.
                if (timeout > 0) {
                    const auto left = ceil<milliseconds>(deadline - steady_clock::now()).count();
                    if (left <= 0) break;
                    timeout = static_cast<int>(left);
                }
            }
        }
        lua_getiuservalue(L, 1, 1);
        return 1;
    }

    static int async_poll(lua_State* L) {
        return next_batch(L, 0);
    }

    static int async_wait(lua_State* L) {
        return next_batch(L, lua::optinteger<int, -1>(L, 2));
    }

    static int event_create(lua_State* L) {
        lua::newudata<async::event>(L);
        return 1;
    }

    static int event_set(lua_State* L) {
        auto& ev = lua::checkudata<async::event>(L, 1);
        lua_pushboolean(L, ev.set());
        return 1;
    }

    static async::event* test_event(lua_State* L, int idx) {
        void* p = luaL_testudata(L, idx, reflection::name_v<async::event>.data());
        return p ? lua::udata_align<async::event>(p) : nullptr;
    }

    static int async_associate(lua_State* L) {
        if (auto* ev = test_event(L, 2)) {
            auto& as = lua::checkudata<lua_async>(L, 1);
            if (as.next_event >= static_cast<lua_Integer>(source_tag - 1) || !as.handle->associate(*ev, as.next_event + 1)) {
                lua_pushboolean(L, 0);
                return 1;
            }
            const auto id = ++as.next_event;
            // Keep both directions on the loop so tokens may refer back to it.
            lua_settop(L, 3);
            push_events(L, 1);
            lua_pushvalue(L, 2);
            lua_pushinteger(L, id);
            lua_rawset(L, -3);
            // A nil token still needs an entry until cancellation.
            lua_createtable(L, 1, 0);
            lua_pushvalue(L, 3);
            lua_rawseti(L, -2, 1);
            lua_rawseti(L, -2, id);
            lua_pushboolean(L, 1);
            return 1;
        }
#if defined(_WIN32)
        auto& as     = lua::checkudata<lua_async>(L, 1);
        net::fd_t fd = checkfd_any(L, 2);
        // Try the OS first. A channel:fd() is a light userdata whose handle
        // may have been recycled since the previous association.
        if (as.handle->associate(fd)) {
            set_socket_owner(L, 1, 2);
            lua_pushboolean(L, 1);
        } else {
            lua_pushboolean(L, fd != net::retired_fd && GetLastError() == ERROR_INVALID_PARAMETER && owns_socket(L, 1, 2));
        }
#else
        lua_pushboolean(L, 1);
#endif
        return 1;
    }

    static int async_associate_file(lua_State* L) {
#if defined(_WIN32)
        auto& as                   = lua::checkudata<lua_async>(L, 1);
        file_handle::value_type fd = tofilefd(L, 2);
        auto [ov_fh, writable]     = as.handle->associate_file(fd);
        if (!ov_fh)
            return lua::return_net_error(L, "associate_file");
        auto fm  = writable ? file_handle::mode::write : file_handle::mode::read;
        FILE* fp = ov_fh.to_file(fm);
        if (!fp) {
            ov_fh.close();
            return lua::return_net_error(L, "associate_file");
        }
        luaL_Stream* stream = lua::tofile(L, 2);
        fclose(stream->f);
        stream->f = fp;
        lua_pushboolean(L, 1);
#else
        lua_pushboolean(L, 1);
#endif
        return 1;
    }

    static int async_cancel(lua_State* L) {
        auto& as = lua::checkudata<lua_async>(L, 1);
        if (auto* ev = test_event(L, 2)) {
            if (lua_getiuservalue(L, 1, 2) == LUA_TNIL) return 0;
            lua_pushvalue(L, 2);
            if (lua_rawget(L, -2) == LUA_TNIL) return 0;
            as.handle->cancel(*ev);
            lua_pushnil(L);
            lua_rawset(L, -3);
            lua_pushvalue(L, 2);
            lua_pushnil(L);
            lua_rawset(L, -3);
            return 0;
        }
        const auto fd = checkfd_any(L, 2);
#if defined(_WIN32)
        if (!owns_socket(L, 1, 2)) return 0;
#endif
        as.handle->cancel(fd);
        return 0;
    }

    static void stop_loop(lua_State* L, int idx) {
        auto& as = lua::checkudata<lua_async>(L, idx);
        if (lua_getiuservalue(L, idx, pending_buffers) == LUA_TNIL) return;
        as.stop_sources();
#if defined(_WIN32)
        // Closing the completion port does not cancel a handle's outstanding
        // I/O. Keep the buffers alive until IOCP has returned every request.
        size_t pending = 0;
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_isuserdata(L, -1)) {
                if (luaL_testudata(L, -1, reflection::name_v<file_request>.data())) {
                    lua_getiuservalue(L, -1, buffer_slot::handle);
                    auto* stream = lua::tofile(L, -1);
                    if (stream->closef && stream->f)
                        as.handle->cancel(reinterpret_cast<net::fd_t>(file_handle::from_file(stream->f).value()));
                    lua_pop(L, 1);
                } else {
                    const auto fd = buffer_fd(L, -1);
                    if (fd != net::retired_fd) as.handle->cancel(fd);
                }
                ++pending;
            }
            lua_pop(L, 1);
        }
        while (pending || as.i < as.n) {
            if (as.i >= as.n) {
                as.i = 0;
                as.n = as.handle->wait(as.completions, -1);
            }
            for (; as.i < as.n; ++as.i) {
                const auto& c = as.completions[as.i];
                if (c.op == async::async_op::read || c.op == async::async_op::write ||
                    c.op == async::async_op::file_read || c.op == async::async_op::file_write) {
                    --pending;
                } else if (c.op == async::async_op::accept && c.status == async::async_status::success) {
                    net::socket::close(static_cast<net::fd_t>(c.bytes_transferred));
                }
            }
        }
#endif
        as.handle->stop();
        as.i = as.n = 0;
        as.completions = {};
        lua_pushnil(L);
        lua_setiuservalue(L, idx, pending_buffers);
        lua_pushnil(L);
        lua_setiuservalue(L, idx, 2);
#if defined(_WIN32)
        lua_pushnil(L);
        lua_setiuservalue(L, idx, socket_owners);
#endif
    }

    static int async_mt_close(lua_State* L) {
        stop_loop(L, 1);
        return 0;
    }

    static int async_stop(lua_State* L) {
        stop_loop(L, 1);
        lua_pushboolean(L, 1);
        return 1;
    }

    // ---- socket buffers ----

    template <class Buffer>
    static int buffer_gc(lua_State* L) {
        // A submitted buffer can only be collected together with its loop.
        if (lua::toudata<Buffer>(L, 1).in_flight) {
            lua_getiuservalue(L, 1, buffer_slot::loop);
            stop_loop(L, lua_gettop(L));
        }
        return lua::udata_destroy<Buffer>(L);
    }

    static void bind_buffer(lua_State* L, int token_idx) {
        lua_pushvalue(L, 1);
        lua_setiuservalue(L, -2, buffer_slot::loop);
        lua_pushvalue(L, 2);
        lua_setiuservalue(L, -2, buffer_slot::handle);
        lua_pushvalue(L, token_idx);
        lua_setiuservalue(L, -2, buffer_slot::token);
    }

    static int async_readbuf(lua_State* L) {
        lua::checkudata<lua_async>(L, 1);
        lua_socket::checkfd(L, 2);
        const lua_Integer size = luaL_checkinteger(L, 3);
        if (size <= 0) return luaL_error(L, "bufsize must be positive");
        luaL_checkany(L, 4);
        lua::newudata<async::read_buf>(L, static_cast<size_t>(size));
        bind_buffer(L, 4);
        return 1;
    }

    static int async_writebuf(lua_State* L) {
        lua::checkudata<lua_async>(L, 1);
        lua_socket::checkfd(L, 2);
        luaL_checkany(L, 3);
        lua::newudata<async::write_buf>(L);
        bind_buffer(L, 3);
        lua_newtable(L);
        lua_setiuservalue(L, -2, buffer_slot::strings);
        return 1;
    }

    static bool submit(async::async& as, net::fd_t fd, async::read_buf& rb, uint64_t id) {
        // Cover both free regions when the ring wraps.
        net::socket::iobuf bufs[2];
        const size_t len = rb.write_len();
        bufs[0].set(rb.write_ptr(), len);
        if (len == rb.free_cap()) return as.submit_read(fd, { bufs, 1 }, id);
        bufs[1].set(rb.wrap_ptr(), rb.free_cap() - len);
        return as.submit_read(fd, bufs, id);
    }

    static bool submit(async::async& as, net::fd_t fd, async::write_buf& wb, uint64_t id) {
        return as.submit_write(fd, wb.build_iov(), id);
    }

    template <class Buffer>
    static int buffer_submit(lua_State* L) {
        auto& buf = lua::checkudata<Buffer>(L, 1);
        lua_getiuservalue(L, 1, buffer_slot::loop);
        auto& as = lua::checkudata<lua_async>(L, -1);
        if (lua_getiuservalue(L, -1, pending_buffers) == LUA_TNIL)
            return lua::return_error(L, "async is stopped");
        if (!buf.can_submit()) {
            lua_pushboolean(L, 0);
            return 1;
        }
        lua_getiuservalue(L, 1, buffer_slot::handle);
        const auto fd = lua_socket::checkfd(L, -1);
        if (fd == net::retired_fd) return lua::return_error(L, "socket is closed");
#if defined(_WIN32)
        if (!owns_socket(L, -3, -1)) return lua::return_socket_error(L, "submit", WSAEINVAL);
#endif
        lua_pop(L, 1);
        lua_pushvalue(L, 1);
        const int id = luaL_ref(L, -2);
        if (!submit(*as.handle, fd, buf, id)) {
            const int err = lua::last_net_error();
            luaL_unref(L, -1, id);
            return lua::return_socket_error(L, "submit", err);
        }
        buf.in_flight = true;
        lua_pushboolean(L, 1);
        return 1;
    }

    static int rb_read(lua_State* L) {
        auto& rb = lua::checkudata<async::read_buf>(L, 1);
        if (lua_isnoneornil(L, 2)) {
            size_t n = rb.size();
            if (n == 0) {
                lua_pushnil(L);
                return 1;
            }
            luaL_Buffer b;
            char* dst = luaL_buffinitsize(L, &b, n);
            rb.consume(dst, n);
            luaL_pushresultsize(&b, n);
            return 1;
        }
        lua_Integer n = luaL_checkinteger(L, 2);
        if (n <= 0) return luaL_error(L, "n must be positive");
        size_t ulen = static_cast<size_t>(n);
        if (rb.size() < ulen) {
            lua_pushnil(L);
            return 1;
        }
        luaL_Buffer b;
        char* dst = luaL_buffinitsize(L, &b, ulen);
        rb.consume(dst, ulen);
        luaL_pushresultsize(&b, ulen);
        return 1;
    }

    static int rb_readline(lua_State* L) {
        auto& rb        = lua::checkudata<async::read_buf>(L, 1);
        size_t seplen   = 0;
        const char* sep = luaL_optlstring(L, 2, "\r\n", &seplen);
        if (seplen == 0) return luaL_error(L, "separator must not be empty");
        size_t n = rb.find(sep, seplen);
        if (n == 0) {
            lua_pushnil(L);
            return 1;
        }
        luaL_Buffer b;
        char* dst = luaL_buffinitsize(L, &b, n);
        rb.consume(dst, n);
        luaL_pushresultsize(&b, n);
        return 1;
    }

    static int wb_write(lua_State* L) {
        auto& wb         = lua::checkudata<async::write_buf>(L, 1);
        size_t len       = 0;
        const char* data = luaL_checklstring(L, 2, &len);
        if (len) {
            lua_getiuservalue(L, 1, buffer_slot::strings);
            lua_pushvalue(L, 2);
            wb.enqueue(data, len, luaL_ref(L, -2));
        }
        lua_pushinteger(L, static_cast<lua_Integer>(wb.get_buffered()));
        return 1;
    }

    // wb:buffered() -> integer
    static int wb_buffered(lua_State* L) {
        auto& wb = lua::checkudata<async::write_buf>(L, 1);
        lua_pushinteger(L, static_cast<lua_Integer>(wb.get_buffered()));
        return 1;
    }

    // wb:close() -- release all queued strings (called on stream close)
    static int wb_close(lua_State* L) {
        auto& wb = lua::checkudata<async::write_buf>(L, 1);
        if (wb.in_flight) {
            lua_getiuservalue(L, 1, buffer_slot::loop);
            if (lua_getiuservalue(L, -1, pending_buffers) != LUA_TNIL)
                return luaL_error(L, "write is in progress");
            wb.in_flight = false;
        }
        lua_getiuservalue(L, 1, buffer_slot::strings);
        wb.clear([L](int ref) { luaL_unref(L, -1, ref); });
        return 0;
    }

    // ---- metatable / module ----

    static void metatable(lua_State* L) {
        static luaL_Reg lib[] = {
            { "readbuf", async_readbuf },
            { "writebuf", async_writebuf },
            { "submit_accept", async_submit_accept },
            { "submit_connect", async_submit_connect },
            { "submit_file_read", async_submit_file_read },
            { "submit_file_write", async_submit_file_write },
            { "submit_poll", async_submit_poll },
            { "associate", async_associate },
            { "associate_file", async_associate_file },
            { "cancel", async_cancel },
            { "poll", async_poll },
            { "wait", async_wait },
            { "stop", async_stop },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        lua_setfield(L, -2, "__index");
        static luaL_Reg mt[] = {
            { "__close", async_mt_close },
            { NULL, NULL }
        };
        luaL_setfuncs(L, mt, 0);
    }

    static int async_create(lua_State* L) {
        lua_Integer max_completions = luaL_optinteger(L, 1, 64);
        if (max_completions <= 0)
            return lua::return_error(L, "max_completions is less than or equal to zero.");
        auto& as  = lua::newudata<lua_async>(L, static_cast<size_t>(max_completions));
        as.handle = async::create();
        if (!as.handle)
            return lua::return_error(L, "failed to create async backend");
        as.refs = luaref_init(L);
        lua_setiuservalue(L, -2, ref_thread);
        lua_newtable(L);
        lua_setiuservalue(L, -2, pending_buffers);
#if defined(_WIN32)
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_setiuservalue(L, -2, socket_owners);
#endif
        lua_pushvalue(L, -1);
        lua_pushcclosure(L, async_completions, 1);
        lua_setiuservalue(L, -2, 1);
        return 1;
    }

    static int luaopen(lua_State* L) {
        struct luaL_Reg l[] = {
            { "create", async_create },
            { "event", event_create },
            { NULL, NULL },
        };
        luaL_newlibtable(L, l);
#if defined(_WIN32)
        lua_newtable(L);
        lua_newtable(L);
        lua_pushliteral(L, "kv");
        lua_setfield(L, -2, "__mode");
        lua_setmetatable(L, -2);
        luaL_setfuncs(L, l, 1);
#else
        luaL_setfuncs(L, l, 0);
#endif

#define SETENUM(E, V)                                                    \
    lua_pushinteger(L, static_cast<lua_Integer>(std::to_underlying(V))); \
    lua_setfield(L, -2, #E)

        SETENUM(SUCCESS, async::async_status::success);
        SETENUM(CLOSE, async::async_status::close);
        SETENUM(ERROR, async::async_status::error);
        SETENUM(CANCEL, async::async_status::cancel);

        SETENUM(OP_READ, async::async_op::read);
        SETENUM(OP_WRITE, async::async_op::write);
        SETENUM(OP_ACCEPT, async::async_op::accept);
        SETENUM(OP_CONNECT, async::async_op::connect);
        SETENUM(OP_FILE_READ, async::async_op::file_read);
        SETENUM(OP_FILE_WRITE, async::async_op::file_write);
        SETENUM(OP_POLL, async::async_op::fd_poll);
        SETENUM(OP_EVENT, async::async_op::event);
#undef SETENUM
        return 1;
    }
}

DEFINE_LUAOPEN(async)

namespace bee::lua {
    template <>
    struct udata<lua_async::lua_async> {
#if defined(_WIN32)
        static inline int nupvalue   = lua_async::socket_owners;
#else
        static inline int nupvalue   = lua_async::ref_thread;
#endif
        static inline auto metatable = bee::lua_async::metatable;
    };
    template <>
    struct udata<async::event> {
        static inline auto metatable = [](lua_State* L) {
            lua_newtable(L);
            lua_pushcfunction(L, lua_async::event_set);
            lua_setfield(L, -2, "set");
            lua_setfield(L, -2, "__index");
        };
    };
    template <>
    struct udata<lua_async::file_request> {
        static inline int nupvalue = lua_async::buffer_slot::strings;
        static void metatable(lua_State* L) {
            lua_pushcfunction(L, lua_async::buffer_gc<lua_async::file_request>);
            lua_setfield(L, -2, "__gc");
        }
    };
    template <>
    struct udata<async::read_buf> {
        static inline int nupvalue = lua_async::buffer_slot::token;
        static inline auto metatable = [](lua_State* L) {
            lua_pushcfunction(L, lua_async::buffer_gc<async::read_buf>);
            lua_setfield(L, -2, "__gc");
            static luaL_Reg lib[] = {
                { "submit", lua_async::buffer_submit<async::read_buf> },
                { "read", lua_async::rb_read },
                { "readline", lua_async::rb_readline },
                { NULL, NULL }
            };
            luaL_newlibtable(L, lib);
            luaL_setfuncs(L, lib, 0);
            lua_setfield(L, -2, "__index");
        };
    };
    template <>
    struct udata<async::write_buf> {
        static inline int nupvalue = lua_async::buffer_slot::strings;
        static inline auto metatable = [](lua_State* L) {
            lua_pushcfunction(L, lua_async::buffer_gc<async::write_buf>);
            lua_setfield(L, -2, "__gc");
            static luaL_Reg lib[] = {
                { "submit", lua_async::buffer_submit<async::write_buf> },
                { "write", lua_async::wb_write },
                { "buffered", lua_async::wb_buffered },
                { "close", lua_async::wb_close },
                { NULL, NULL }
            };
            luaL_newlibtable(L, lib);
            luaL_setfuncs(L, lib, 0);
            lua_setfield(L, -2, "__index");
        };
    };
}
