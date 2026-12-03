#if defined(_WIN32)
#    ifndef _CRT_SECURE_NO_WARNINGS
#        define _CRT_SECURE_NO_WARNINGS
#    endif

#    include "bee_utf8_crt.h"

#    include <Windows.h>
#    include <bee/utility/dynarray.h>
#    include <bee/win/cwtf8.h>
#    include <errno.h>
#    include <io.h>

#    include <array>
#    include <atomic>
#    include <cassert>
#    include <cstring>
#    include <optional>
#    include <string>
#    include <string_view>

namespace {
    struct spinlock {
        struct guard {
            explicit guard(spinlock& lock) noexcept
                : plock(std::addressof(lock)) {
                plock->lock();
            }
            ~guard() noexcept {
                plock->unlock();
            }
            spinlock* plock;
        };
        void lock() noexcept {
            for (;;) {
                if (!l.exchange(true, std::memory_order_acquire)) {
                    return;
                }
                while (l.load(std::memory_order_relaxed)) {
                    YieldProcessor();
                }
            }
        }
        void unlock() noexcept {
            l.store(false, std::memory_order_release);
        }
        std::atomic<bool> l = { false };
    };
    std::optional<std::wstring> u2w(std::string_view str) noexcept {
        if (str.empty()) {
            return std::wstring {};
        }
        std::wstring wresult(str.size(), L'\0');
        size_t wlen = wresult.size();
        if (!wtf8_to_utf16(str.data(), str.size(), wresult.data(), &wlen)) {
            return std::nullopt;
        }
        wresult.resize(wlen);
        return wresult;
    }

    std::optional<std::wstring> u2w(const char* str) noexcept {
        if (str == nullptr) {
            return std::nullopt;
        }
        return u2w(std::string_view(str));
    }

    template <size_t N>
    struct ringbuff {
        std::array<void*, N> data {};
        size_t n = 0;
        void push(void* v) {
            n = (n + 1) % N;
            free(data[n]);
            data[n] = v;
        }
    };
}

static spinlock getenv_lock;
static ringbuff<64> getenv_rets;

FILE* __cdecl utf8_fopen(const char* filename, const char* mode) {
    auto wfilename = u2w(filename);
    auto wmode     = u2w(mode);
    if (!wfilename || !wmode) {
        errno = EINVAL;
        return NULL;
    }
    return _wfopen(wfilename->c_str(), wmode->c_str());
}

FILE* __cdecl utf8_freopen(const char* filename, const char* mode, FILE* stream) {
    auto wfilename = u2w(filename);
    auto wmode     = u2w(mode);
    if (!wfilename || !wmode) {
        fclose(stream); // freopen closes the stream even when it fails
        errno = EINVAL;
        return NULL;
    }
    return _wfreopen(wfilename->c_str(), wmode->c_str(), stream);
}

FILE* __cdecl utf8_popen(const char* command, const char* type) {
    auto wcommand = u2w(command);
    auto wtype    = u2w(type);
    if (!wcommand || !wtype) {
        errno = EINVAL;
        return NULL;
    }
    return _wpopen(wcommand->c_str(), wtype->c_str());
}

int __cdecl utf8_system(const char* command) {
    if (command == NULL) {
        return _wsystem(NULL);
    }
    auto wcommand = u2w(command);
    if (!wcommand) {
        errno = EINVAL;
        return -1;
    }
    return _wsystem(wcommand->c_str());
}

int __cdecl utf8_remove(const char* filename) {
    auto wfilename = u2w(filename);
    if (!wfilename) {
        errno = EINVAL;
        return -1;
    }
    return _wremove(wfilename->c_str());
}

int __cdecl utf8_rename(const char* oldfilename, const char* newfilename) {
    auto woldfilename = u2w(oldfilename);
    auto wnewfilename = u2w(newfilename);
    if (!woldfilename || !wnewfilename) {
        errno = EINVAL;
        return -1;
    }
    return _wrename(woldfilename->c_str(), wnewfilename->c_str());
}

char* __cdecl utf8_getenv(const char* varname) {
    auto wvarname = u2w(varname);
    if (!wvarname) {
        errno = EINVAL;
        return NULL;
    }
    wchar_t* wstr = _wgetenv(wvarname->c_str());
    if (!wstr) {
        return NULL;
    }
    size_t wlen = wcslen(wstr);
    size_t len  = wlen * 3 + 1;
    char* str   = (char*)malloc(len);
    if (!str) {
        return NULL;
    }
    wtf8_from_utf16(wstr, wlen, str, &len);
    str[len] = '\0';

    spinlock::guard _(getenv_lock);
    getenv_rets.push(str);
    return str;
}

char* __cdecl utf8_tmpnam(char* buffer) {
    wchar_t tmp[L_tmpnam];
    if (!_wtmpnam(tmp)) {
        return NULL;
    }
    size_t wlen = wcslen(tmp);
    std::string encoded(wlen * 3, '\0');
    size_t len = encoded.size();
    wtf8_from_utf16(tmp, wlen, encoded.data(), &len);
    if (len >= L_tmpnam) {
        return NULL;
    }
    std::memcpy(buffer, encoded.data(), len);
    buffer[len] = '\0';
    return buffer;
}

void* __stdcall utf8_LoadLibraryExA(const char* filename, void* file, unsigned long flags) {
    auto wfilename = u2w(filename);
    if (!wfilename) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    return LoadLibraryExW(wfilename->c_str(), file, flags);
}

unsigned long __stdcall utf8_GetModuleFileNameA(void* module, char* filename, unsigned long size) {
    wchar_t tmp[MAX_PATH + 1];
    DWORD tmplen = GetModuleFileNameW((HMODULE)module, tmp, MAX_PATH + 1);
    if (tmplen == 0) {
        return 0;
    }
    char encoded[(MAX_PATH + 1) * 3];
    size_t len = sizeof(encoded);
    wtf8_from_utf16(tmp, tmplen, encoded, &len);
    if (len >= size) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    std::memcpy(filename, encoded, len);
    filename[len] = '\0';
    return (unsigned long)len;
}

unsigned long __stdcall utf8_FormatMessageA(
    unsigned long dwFlags,
    const void* lpSource,
    unsigned long dwMessageId,
    unsigned long dwLanguageId,
    char* lpBuffer,
    unsigned long nSize,
    va_list* Arguments
) {
    wchar_t tmp[1024];
    DWORD tmplen = FormatMessageW(dwFlags, lpSource, dwMessageId, dwLanguageId, tmp, 1024, Arguments);
    if (tmplen == 0) {
        return 0;
    }
    char encoded[1024 * 3];
    size_t len = sizeof(encoded);
    wtf8_from_utf16(tmp, tmplen, encoded, &len);
    if (len >= nSize) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    std::memcpy(lpBuffer, encoded, len);
    lpBuffer[len] = '\0';
    return (unsigned long)len;
}

static void ConsoleWrite(FILE* stream, std::string_view str) {
    HANDLE handle = (HANDLE)_get_osfhandle(_fileno(stream));
    if (FILE_TYPE_CHAR == GetFileType(handle)) {
        if (auto r = u2w(str); r && !r->empty()) {
            if (WriteConsoleW(handle, r->data(), (DWORD)r->size(), NULL, NULL)) {
                return;
            }
        }
    }
    fwrite(str.data(), sizeof(char), str.size(), stream);
    fflush(stream);
}

void utf8_ConsoleWrite(const char* str, size_t len) {
    ConsoleWrite(stdout, { str, len });
}

void utf8_ConsoleNewLine() {
    HANDLE handle = (HANDLE)_get_osfhandle(_fileno(stdout));
    if (FILE_TYPE_CHAR == GetFileType(handle)) {
        if (WriteConsoleW(handle, L"\n", 1, NULL, NULL)) {
            return;
        }
    }
    fwrite("\n", sizeof(char), 1, stdout);
    fflush(stdout);
}

void utf8_ConsoleError(const char* fmt, const char* param) {
    std::array<char, 256> buffer;
    size_t len = (size_t)snprintf(buffer.data(), buffer.size(), fmt, param);
    if (len < buffer.size()) {
        ConsoleWrite(stderr, { buffer.data(), len });
        return;
    }
    bee::dynarray<char> str(len + 1);
    len = snprintf(str.data(), str.size(), fmt, param);
    ConsoleWrite(stderr, { str.data(), len });
}

#endif
