#include <Windows.h>
#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/file.h>
#include <bee/lua/module.h>
#include <bee/lua/path_check.h>
#include <bee/lua/udata.h>
#include <bee/win/console.h>
#include <bee/win/file_holders.h>
#include <bee/win/unicode.h>
#include <bee/win/wtf8.h>
#include <fcntl.h>
#include <io.h>
#include <optional>

namespace bee::lua_windows {
    static int lu2a(lua_State* L) {
        if (!lua::try_push_string(L, win::u2a(lua::checkstrview(L, 1)))) {
            return lua_error(L);
        }
        return 1;
    }

    static int la2u(lua_State* L) {
        if (!lua::try_push_string(L, win::a2u(lua::checkstrview(L, 1)))) {
            return lua_error(L);
        }
        return 1;
    }

    static int filemode(lua_State* L) {
        luaL_Stream* p = lua::tofile(L, 1);
        auto mode      = lua::checkstrview(L, 2);
        if (!p || !p->closef || !p->f) {
            return lua::return_error(L, "bad file descriptor");
        }
        int ok = _setmode(_fileno(p->f), mode[0] == 'b' ? _O_BINARY : _O_TEXT);
        if (ok == -1) {
            return lua::return_crt_error(L, "filemode");
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    static int isatty(lua_State* L) {
        luaL_Stream* p = lua::tofile(L, 1);
        if (!p || !p->closef || !p->f) {
            lua_pushboolean(L, 0);
            return 1;
        }
        HANDLE handle = (HANDLE)_get_osfhandle(_fileno(p->f));
        lua_pushboolean(L, FILE_TYPE_CHAR == GetFileType(handle));
        return 1;
    }

    static int write_console(lua_State* L) {
        luaL_Stream* p = lua::tofile(L, 1);
        auto str       = lua::checkstrview(L, 2);
        if (!p || !p->closef || !p->f) {
            return lua::return_error(L, "bad file descriptor");
        }
        std::optional<int> error;
        {
            auto msg = wtf8::u2w(str);
            if (msg) {
                HANDLE handle = (HANDLE)_get_osfhandle(_fileno(p->f));
                size_t written;
                if (win::write_console(handle, *msg, written)) {
                    lua_pushinteger(L, static_cast<lua_Integer>(written));
                    return 1;
                }
                error = static_cast<int>(GetLastError());
            }
        }
        if (!error) {
            return lua::return_error(L, "invalid UTF-8 in msg");
        }
        lua_pushnil(L);
        lua::push_sys_error(L, "write_console", *error);
        return 2;
    }

    static int is_ssd(lua_State* L) {
        const char* DriveString          = luaL_checkstring(L, 1);
        wchar_t DeviceFullpath[MAX_PATH] = L"\\\\.\\X:";
        DeviceFullpath[4]                = (wchar_t)DriveString[0];
        HANDLE Device                    = CreateFileW(DeviceFullpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (Device == INVALID_HANDLE_VALUE) {
            return 0;
        }
        STORAGE_PROPERTY_QUERY Query {};
        Query.PropertyId = StorageDeviceSeekPenaltyProperty;
        Query.QueryType  = PropertyStandardQuery;
        DWORD Count;
        DEVICE_SEEK_PENALTY_DESCRIPTOR Result {};
        if (!DeviceIoControl(Device, IOCTL_STORAGE_QUERY_PROPERTY, &Query, sizeof(Query), &Result, sizeof(Result), &Count, nullptr)) {
            CloseHandle(Device);
            return 0;
        }
        CloseHandle(Device);
        lua_pushboolean(L, !Result.IncursSeekPenalty);
        return 1;
    }

    static int find_file_holders(lua_State* L) {
        auto pathstr = lua::checkstrview(L, 1);
        auto& holders = lua::scoped<std::set<uint32_t>>(L);
        path_error error;
        {
            std::wstring filepath;
            error = check_path(pathstr, filepath);
            if (error == path_error::none) {
                holders = bee::win::find_file_holders(filepath);
            }
        }
        if (error != path_error::none) {
            return luaL_argerror(L, 1, path_error_message(error));
        }
        lua_createtable(L, (int)holders.size(), 0);
        int index = 1;
        while (!holders.empty()) {
            // Destroy the node and the debug iterator before calling Lua.
            const auto pid = holders.extract(holders.begin()).value();
            lua_pushinteger(L, pid);
            lua_rawseti(L, -2, index++);
        }
        return 1;
    }

    static int process_name(lua_State* L) {
        auto pid        = (uint32_t)luaL_checkinteger(L, 1);
        HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProcess) {
            return 0;
        }
        WCHAR path[MAX_PATH];
        DWORD size = MAX_PATH;
        if (!QueryFullProcessImageNameW(hProcess, 0, path, &size)) {
            CloseHandle(hProcess);
            return 0;
        }
        CloseHandle(hProcess);
        std::wstring_view full(path, size);
        auto pos = full.rfind(L'\\');
        auto name = pos != std::wstring_view::npos ? full.substr(pos + 1) : full;
        if (!lua::try_push_string(L, wtf8::w2u(name))) {
            return lua_error(L);
        }
        return 1;
    }

    static int luaopen(lua_State* L) {
        luaL_Reg lib[] = {
            { "u2a", lu2a },
            { "a2u", la2u },
            { "filemode", filemode },
            { "isatty", isatty },
            { "write_console", write_console },
            { "is_ssd", is_ssd },
            { "find_file_holders", find_file_holders },
            { "process_name", process_name },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        return 1;
    }
}

DEFINE_LUAOPEN(windows)
