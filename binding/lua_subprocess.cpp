#include <bee/lua/array.h>
#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/file.h>
#include <bee/lua/module.h>
#include <bee/lua/path_view_ref.h>
#include <bee/lua/udata.h>
#include <bee/nonstd/filesystem.h>
#include <bee/nonstd/unreachable.h>
#include <bee/subprocess.h>
#include <bee/subprocess/process_select.h>
#include <errno.h>
#include <signal.h>

#include <optional>
#include <string>
#include <utility>

#if defined(_WIN32)
#    include <Windows.h>
#else
#    include <unistd.h>
#endif

namespace bee::lua_subprocess {
    namespace process {
        static auto& to(lua_State* L, int idx) {
            return lua::checkudata<subprocess::process>(L, idx);
        }

        static void process_detach(lua_State* L, subprocess::process& process) {
            if (!process.detach()) {
                lua_pushfstring(L, "subprocess(%d) may become a zombie process", process.get_id());
                lua_warning(L, lua_tostring(L, -1), 0);
                lua_pop(L, 1);
            }
        }

        static void process_close_std(lua_State* L, const char* name) {
            if (LUA_TUSERDATA != lua_getfield(L, -1, name)) {
                lua_pop(L, 1);
                return;
            }
            if (!lua_getmetatable(L, -1)) {
                lua_pop(L, 2);
                return;
            }
            if (LUA_TFUNCTION != lua_getfield(L, -1, "__close")) {
                lua_pop(L, 3);
                return;
            }
            lua_remove(L, -2);
            lua_insert(L, -2);
            lua_call(L, 1, 0);
        }

        static void process_close_std(lua_State* L) {
            if (LUA_TTABLE == lua_getiuservalue(L, 1, 1)) {
                process_close_std(L, "stdin");
                process_close_std(L, "stdout");
                process_close_std(L, "stderr");
            }
            lua_pop(L, 1);
        }

        static int detach(lua_State* L) {
            auto& self = to(L, 1);
            process_close_std(L);
            lua_pushboolean(L, self.detach());
            return 1;
        }

        static int mt_close(lua_State* L) {
            auto& self = to(L, 1);
            process_close_std(L);
            process_detach(L, self);
            return 0;
        }

        static int mt_gc(lua_State* L) {
            auto& self = to(L, 1);
            process_detach(L, self);
            self.~process();
            return 0;
        }

        static int wait(lua_State* L) {
            auto& self  = to(L, 1);
            auto status = self.wait();
            if (status) {
                lua_pushinteger(L, (lua_Integer)*status);
                return 1;
            }
            return lua::return_sys_error(L, "subprocess::wait");
        }

        static int kill(lua_State* L) {
            auto& self  = to(L, 1);
            auto signum = lua::optinteger<int, SIGTERM>(L, 2);
            bool ok     = self.kill(signum);
            lua_pushboolean(L, ok);
            return 1;
        }

        static int get_id(lua_State* L) {
            auto& self = to(L, 1);
            lua_pushinteger(L, static_cast<lua_Integer>(self.get_id()));
            return 1;
        }

        static int is_running(lua_State* L) {
            auto& self = to(L, 1);
            lua_pushboolean(L, self.is_running());
            return 1;
        }

        static int resume(lua_State* L) {
            auto& self = to(L, 1);
            lua_pushboolean(L, self.resume());
            return 1;
        }

        static int native_handle(lua_State* L) {
            auto& self = to(L, 1);
#if defined(_WIN32)
            lua_pushlightuserdata(L, self.native_handle());
#else
            lua_pushlightuserdata(L, (void*)(intptr_t)self.native_handle());
#endif
            return 1;
        }

        static int mt_index(lua_State* L) {
            lua_pushvalue(L, 2);
            if (LUA_TNIL != lua_rawget(L, lua_upvalueindex(1))) {
                return 1;
            }
            if (LUA_TTABLE == lua_getiuservalue(L, 1, 1)) {
                lua_pushvalue(L, 2);
                if (LUA_TNIL != lua_rawget(L, -2)) {
                    return 1;
                }
            }
            return 0;
        }

        static bool set_uservalue(lua_State* L, const char* name) {
            if (LUA_TTABLE != lua_getiuservalue(L, -1, 1)) {
                lua_pop(L, 1);
                lua_newtable(L);
                lua_pushvalue(L, -1);
                if (!lua_setiuservalue(L, -3, 1)) {
                    lua_remove(L, -3);
                    lua_pop(L, 1);
                    return false;
                }
            }
            lua_rotate(L, -3, 2);
            lua_setfield(L, -2, name);
            lua_pop(L, 1);
            return true;
        }

        static void metatable(lua_State* L) {
            static luaL_Reg lib[] = {
                { "wait", wait },
                { "kill", kill },
                { "get_id", get_id },
                { "is_running", is_running },
                { "resume", resume },
                { "native_handle", native_handle },
                { "detach", detach },
                { NULL, NULL }
            };
            luaL_newlibtable(L, lib);
            luaL_setfuncs(L, lib, 0);
            lua_pushcclosure(L, mt_index, 1);
            lua_setfield(L, -2, "__index");
            static luaL_Reg mt[] = {
                { "__close", mt_close },
                { "__gc", mt_gc },
                { NULL, NULL }
            };
            luaL_setfuncs(L, mt, 0);
        }

        static int constructor(lua_State* L, subprocess::spawn& spawn) {
            lua::newudata<subprocess::process>(L, spawn);
            return 1;
        }
    }

    namespace spawn {
        static bool cast_cwd(lua_State* L, path_view_ref& cwd, std::string& err) {
            lua_getfield(L, 1, "cwd");
            switch (lua_type(L, -1)) {
            case LUA_TSTRING:
            case LUA_TUSERDATA:
                cwd = path_view_ref(L, -1);
                lua_pop(L, 1);
                if (cwd.error() != path_error::none) {
                    err = cwd.error() == path_error::contains_nul ? "cwd contains NUL" : "invalid UTF-8 in cwd";
                    return false;
                }
                return true;
            default:
                lua_pop(L, 1);
                return true;
            }
        }

        static void cast_args_array(lua_State* L, int idx, subprocess::args_t& args) {
            luaL_checkstack(L, 2, "too many nested process arguments");
            const lua_Integer n = luaL_len(L, idx);
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_geti(L, idx, i);
                switch (lua_type(L, -1)) {
                case LUA_TSTRING:
                    args.push(lua::checkstrview(L, -1));
                    break;
                case LUA_TUSERDATA: {
                    const auto& path = lua::checkudata<fs::path>(L, -1);
                    args.push(path.native());
                    break;
                }
                case LUA_TTABLE:
                    cast_args_array(L, lua_absindex(L, -1), args);
                    break;
                default:
                    luaL_error(L, "Unsupported type: %s.", lua_typename(L, lua_type(L, -1)));
                    break;
                }
                lua_pop(L, 1);
            }
        }

        static file_handle cast_stdio(lua_State* L, const char* name, const file_handle handle) {
            const bool input = strcmp(name, "stdin") == 0;
            switch (lua_getfield(L, 1, name)) {
            case LUA_TUSERDATA: {
                luaL_Stream* p = lua::tofile(L, -1);
                if (!p->closef) {
                    lua_pop(L, 1);
                    return {};
                }
                return file_handle::dup(p->f);
            }
            case LUA_TBOOLEAN: {
                if (!lua_toboolean(L, -1)) {
                    lua_pop(L, 1);
                    lua_pushnil(L);
                    return subprocess::create_nul_file(input);
                }
                lua_pop(L, 1);
                auto& file = lua::newfile(L);
                auto pipe  = subprocess::pipe::open();
                if (!pipe) {
                    lua_pop(L, 1);
                    return {};
                }
                file = input ? pipe.wr.to_file(file_handle::mode::write) : pipe.rd.to_file(file_handle::mode::read);
                if (!file) {
                    pipe.rd.close();
                    pipe.wr.close();
                    lua_pop(L, 1);
                    return {};
                }
                return input ? pipe.rd : pipe.wr;
            }
            case LUA_TSTRING: {
                if (strcmp(name, "stderr") == 0 && strcmp(lua_tostring(L, -1), "stdout") == 0 && handle) {
                    lua_pop(L, 1);
                    lua_pushvalue(L, -1);
                    return handle;
                }
                if (strcmp(lua_tostring(L, -1), "nul") == 0) {
                    lua_pop(L, 1);
                    lua_pushnil(L);
                    return subprocess::create_nul_file(input);
                }
                break;
            }
            default:
                break;
            }
            lua_pop(L, 1);
            return {};
        }

        static file_handle cast_stdio(lua_State* L, subprocess::spawn& self, const char* name, subprocess::stdio type, const file_handle handle = {}) {
            file_handle f = cast_stdio(L, name, handle);
            if (f) {
                self.redirect(type, f);
            }
            return f;
        }

        static bool cast_env(lua_State* L, subprocess::spawn& self, subprocess::envbuilder& builder, std::string& err) {
            if (LUA_TTABLE == lua_getfield(L, 1, "env")) {
                lua_pushnil(L);
                while (lua_next(L, -2)) {
                    if (LUA_TSTRING == lua_type(L, -1)) {
                        builder.set(lua::checkstrview(L, -2), lua::checkstrview(L, -1));
                    } else {
                        builder.del(lua::checkstrview(L, -2));
                    }
                    lua_pop(L, 1);
                }
            }
            // On POSIX the builder borrows keys and values from this table.
            if (auto msg = builder.error_message(); msg) {
                err = std::move(*msg);
                return false;
            }
            self.env(builder.release());
            lua_pop(L, 1);
            return true;
        }

        static void cast_suspended(lua_State* L, subprocess::spawn& self) {
            if (LUA_TBOOLEAN == lua_getfield(L, 1, "suspended")) {
                if (lua_toboolean(L, -1)) {
                    self.suspended();
                }
            }
            lua_pop(L, 1);
        }

        static void cast_detached(lua_State* L, subprocess::spawn& self) {
            if (LUA_TBOOLEAN == lua_getfield(L, 1, "detached")) {
                if (lua_toboolean(L, -1)) {
                    self.detached();
                }
            }
            lua_pop(L, 1);
        }

#if defined(_WIN32)
        static void cast_option(lua_State* L, subprocess::spawn& self) {
            if (LUA_TSTRING == lua_getfield(L, 1, "console")) {
                auto console = lua::checkstrview(L, -1);
                if (console == "new") {
                    self.set_console(subprocess::console::eNew);
                } else if (console == "disable") {
                    self.set_console(subprocess::console::eDisable);
                } else if (console == "inherit") {
                    self.set_console(subprocess::console::eInherit);
                } else if (console == "detached") {
                    self.set_console(subprocess::console::eDetached);
                }
            }
            lua_pop(L, 1);

            if (LUA_TBOOLEAN == lua_getfield(L, 1, "hideWindow")) {
                if (lua_toboolean(L, -1)) {
                    self.hide_window();
                }
            }
            lua_pop(L, 1);

            if (LUA_TBOOLEAN == lua_getfield(L, 1, "searchPath")) {
                if (lua_toboolean(L, -1)) {
                    self.search_path();
                }
            }
            lua_pop(L, 1);
        }
#else
        static void cast_option(lua_State*, subprocess::spawn&) {}
#endif

        struct spawn_context {
            subprocess::spawn spawn;
            subprocess::args_t args;
            subprocess::envbuilder env;
            path_view_ref cwd;
            std::string error;
        };

        static int spawn(lua_State* L) {
            luaL_checktype(L, 1, LUA_TTABLE);
            auto& ctx   = lua::scoped<spawn_context>(L);
            auto& spawn = ctx.spawn;
            cast_args_array(L, 1, ctx.args);
            if (auto msg = ctx.args.error_message()) {
                ctx.error = std::move(*msg);
            }
            if (!ctx.error.empty()) {
                return lua::return_error(L, ctx.error);
            }
            if (ctx.args.size() == 0) {
                return lua::return_error(L, "no process");
            }

            if (!cast_cwd(L, ctx.cwd, ctx.error) || !cast_env(L, spawn, ctx.env, ctx.error)) {
                return lua::return_error(L, ctx.error);
            }
            cast_suspended(L, spawn);
            cast_option(L, spawn);
            cast_detached(L, spawn);

            file_handle f_stdin  = cast_stdio(L, spawn, "stdin", subprocess::stdio::eInput);
            file_handle f_stdout = cast_stdio(L, spawn, "stdout", subprocess::stdio::eOutput);
            file_handle f_stderr = cast_stdio(L, spawn, "stderr", subprocess::stdio::eError, f_stdout);
            if (!spawn.exec(ctx.args, ctx.cwd)) {
                return lua::return_sys_error(L, "subprocess::spawn");
            }
            process::constructor(L, spawn);
            if (f_stderr) {
                process::set_uservalue(L, "stderr");
            }
            if (f_stdout) {
                process::set_uservalue(L, "stdout");
            }
            if (f_stdin) {
                process::set_uservalue(L, "stdin");
            }
            return 1;
        }
    }

    static int select(lua_State* L) {
        luaL_checktype(L, 1, LUA_TTABLE);
        auto timeout = lua::optinteger<int, -1>(L, 2);
        const auto len = luaL_len(L, 1);
        luaL_argcheck(L, len >= 0 && lua::checklimit<size_t>(len), 1, "invalid process count");
        const size_t n = static_cast<size_t>(len);
        auto set = lua::newarray<subprocess::process_handle>(L, n);
        for (size_t i = 0; i < n; ++i) {
            lua_geti(L, 1, i + 1);
            const auto& p = lua::checkudata<subprocess::process>(L, -1);
            set[i]        = p.native_handle();
            lua_pop(L, 1);
        }
        switch (subprocess::process_select(set, timeout)) {
        case subprocess::status::success:
            lua_pushboolean(L, 1);
            return 1;
        case subprocess::status::timeout:
            lua_pushboolean(L, 1);
            return 1;
        case subprocess::status::failed: {
            return lua::return_sys_error(L, "process_select");
        }
        default:
            std::unreachable();
        }
    }

    static int peek(lua_State* L) {
        luaL_Stream* p = lua::tofile(L, 1);
        if (!p->closef) {
            return lua::return_error(L, "bad file descriptor");
        }
        int n = subprocess::pipe::peek(file_handle::from_file(p->f));
        if (n < 0) {
            return lua::return_sys_error(L, "subprocess::peek");
        }
        lua_pushinteger(L, n);
        return 1;
    }

    static int read(lua_State* L) {
        auto* p = lua::tofile(L, 1);
        int len = lua::optinteger<int, LUAL_BUFFERSIZE>(L, 2);
        luaL_argcheck(L, len > 0, 2, "invalid read size");
        auto h = p->closef ? file_handle::from_file(p->f) : file_handle {};
        if (!h) {
            errno = EBADF;
            return luaL_fileresult(L, 0, nullptr);
        }
        luaL_Buffer b;
        char* buf = luaL_buffinitsize(L, &b, static_cast<size_t>(len));
        int result;
        switch (subprocess::pipe::read(h, result, buf, len)) {
        case subprocess::pipe::read_status::success:
            luaL_pushresultsize(&b, static_cast<size_t>(result));
            return 1;
        case subprocess::pipe::read_status::wait:
            lua_pushboolean(L, 0);
            return 1;
        case subprocess::pipe::read_status::close:
            lua_pushnil(L);
            return 1;
        case subprocess::pipe::read_status::failed:
            lua_pushnil(L);
            lua::push_sys_error(L, "subprocess::read", result);
            lua_pushinteger(L, result);
            return 3;
        }
        std::unreachable();
    }

    static int lsetenv(lua_State* L) {
        auto name  = lua::checkstrview(L, 1);
        auto value = lua::checkstrview(L, 2);
#if defined(_WIN32)
        lua_pushfstring(L, "%s=%s", name.data(), value.data());
        int ok = ::_putenv(lua_tostring(L, -1));
        if (ok == -1) {
            return lua::return_crt_error(L, "_putenv");
        }
        lua_pushboolean(L, 1);
        return 1;
#else
        int ok = ::setenv(name.data(), value.data(), 1);
        if (ok == -1) {
            return lua::return_crt_error(L, "setenv");
        }
        lua_pushboolean(L, 1);
        return 1;
#endif
    }

    static int get_id(lua_State* L) {
#if defined(_WIN32)
        lua_pushinteger(L, ::GetCurrentProcessId());
#else
        lua_pushinteger(L, ::getpid());
#endif
        return 1;
    }

    static const char script_quotearg[] = R"(
local s = ...
if type(s) ~= 'string' then
    s = tostring(s)
end
if #s == 0 then
    return '""'
end
if not s:find('[ \t\"]', 1) then
    return s
end
if not s:find('[\"\\]', 1) then
    return '"'..s..'"'
end
local quote_hit = true
local t = {}
t[#t+1] = '"'
for i = #s, 1, -1 do
    local c = s:sub(i,i)
    t[#t+1] = c
    if quote_hit and c == '\\' then
        t[#t+1] = '\\'
    elseif c == '"' then
        quote_hit = true
        t[#t+1] = '\\'
    else
        quote_hit = false
    end
end
t[#t+1] = '"'
for i = 1, #t // 2 do
    local tmp = t[i]
    t[i] = t[#t-i+1]
    t[#t-i+1] = tmp
end
return table.concat(t)
)";

    template <size_t N>
    static int lua_pushscript(lua_State* L, const char (&script)[N]) {
        if (luaL_loadbuffer(L, script, N - 1, "=module 'bee.subprocess'") != LUA_OK) {
            return lua_error(L);
        }
        return 1;
    }

    static int luaopen(lua_State* L) {
        static luaL_Reg lib[] = {
            { "spawn", spawn::spawn },
            { "select", select },
            { "peek", peek },
            { "read", read },
            { "setenv", lsetenv },
            { "get_id", get_id },
            { "quotearg", NULL },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);

        lua_pushscript(L, script_quotearg);
        lua_setfield(L, -2, "quotearg");
        return 1;
    }
}

DEFINE_LUAOPEN(subprocess)

namespace bee::lua {
    template <>
    struct udata<subprocess::process> {
        static inline int nupvalue   = 1;
        static inline auto metatable = bee::lua_subprocess::process::metatable;
    };
}
