#pragma once

#include <bee/sys/file_handle.h>
#include <bee/utility/dynarray.h>

#include <utility>

namespace bee::subprocess {
    struct environment {
#if defined(_WIN32)
        using value_type = wchar_t;
#else
        using value_type = char*;
#endif
        using ptr_type = dynarray<value_type>;
        ptr_type v;
        environment(std::nullptr_t) noexcept
            : v() {}
        environment(ptr_type&& o) noexcept
            : v(std::move(o)) {}
        environment(environment&& o) noexcept
            : v(std::move(o.v)) {}
        ~environment() noexcept {
#if !defined(_WIN32)
            if (!v.empty()) {
                for (char** p = v.data(); *p; ++p) {
                    delete[] (*p);
                }
            }
#endif
        }
        environment(const environment&)            = delete;
        environment& operator=(const environment&) = delete;
        environment& operator=(environment&& o) noexcept {
            std::swap(v, o.v);
            return *this;
        }
        operator bool() const noexcept {
            return !v.empty();
        }
        operator value_type*() noexcept {
            return v.data();
        }
    };

    enum class stdio {
        eInput,
        eOutput,
        eError,
    };

    // Redirects are owned as soon as they are installed. A later argument
    // conversion or exec can fail. stderr may share the stdout handle.
    inline void close_redirects(file_handle::value_type (&fds)[3]) noexcept {
        for (int i = 0; i < 3; ++i) {
            auto handle = file_handle::from_native(fds[i]);
            if (!handle) {
                continue;
            }
            for (int j = i; j < 3; ++j) {
                if (fds[j] == handle.value()) {
                    fds[j] = file_handle {}.value();
                }
            }
            handle.close();
        }
    }

    namespace pipe {
        struct open_result {
            file_handle rd;
            file_handle wr;
            operator bool() const noexcept {
                return rd && wr;
            }
        };
        open_result open() noexcept;
        int peek(file_handle h) noexcept;

        enum class read_status {
            success,
            wait,
            close,
            failed,
        };
        // result is the byte count on success or the system error code on failure.
        read_status read(file_handle h, int& result, char* buf, int len) noexcept;
    }
}
