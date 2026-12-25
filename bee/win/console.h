#pragma once

#include <Windows.h>

#include <string_view>

namespace bee::win {
    // The CRT shim also links into standalone Lua without the Bee library.
    // Report partial progress so its fallback never repeats a written prefix.
    inline bool write_console(HANDLE out, std::wstring_view text, size_t& written) noexcept {
        constexpr size_t limit = 32 * 1024;
        written = 0;
        do {
            size_t n = text.size();
            if (n > limit) {
                n = limit;
                if (text[n - 1] >= 0xd800 && text[n - 1] <= 0xdbff)
                    --n;
            }
            DWORD count;
            if (!WriteConsoleW(out, text.data(), static_cast<DWORD>(n), &count, nullptr))
                return false;
            if (!count && n) {
                SetLastError(ERROR_WRITE_FAULT);
                return false;
            }
            written += count;
            text.remove_prefix(count);
        } while (!text.empty());
        return true;
    }

    // Log blocks may be arbitrarily large. Convert in bounded chunks and
    // retain the Windows replacement-character policy for malformed UTF-8.
    inline bool write_console_utf8(HANDLE out, std::string_view text) noexcept {
        constexpr int limit = 32 * 1024;
        wchar_t buffer[limit];
        while (!text.empty()) {
            size_t n = text.size();
            if (n > limit) {
                n = limit;
                while (n > limit - 3 && (text[n] & 0xc0) == 0x80)
                    --n;
            }
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(n), buffer, limit);
            size_t written;
            if (!len || !write_console(out, { buffer, static_cast<size_t>(len) }, written))
                return false;
            text.remove_prefix(n);
        }
        return true;
    }
}
