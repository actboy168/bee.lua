#pragma once

#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#    include <bee/win/wtf8.h>
#endif

namespace bee {
    enum class path_error {
        none,
        invalid_utf8,
        contains_nul,
    };

    inline const char* path_error_message(path_error e) noexcept {
        switch (e) {
        case path_error::none:
            return "";
        case path_error::invalid_utf8:
            return "invalid UTF-8 in path";
        case path_error::contains_nul:
            return "path contains NUL";
        }
        return "";
    }

#if defined(_WIN32)
    // Windows paths must be convertible to UTF-16; on every platform a path
    // cannot contain NUL (Win32 and POSIX both treat paths as C strings).
    // On success `out` holds the converted path.
    inline path_error check_path(std::string_view str, std::wstring& out) noexcept {
        if (str.find('\0') != std::string_view::npos) {
            return path_error::contains_nul;
        }
        auto w = wtf8::u2w(str);
        if (!w) {
            return path_error::invalid_utf8;
        }
        out = std::move(*w);
        return path_error::none;
    }
#endif

    inline path_error check_path(std::string_view str) noexcept {
#if defined(_WIN32)
        std::wstring out;
        return check_path(str, out);
#else
        if (str.find('\0') != std::string_view::npos) {
            return path_error::contains_nul;
        }
        return path_error::none;
#endif
    }
}
