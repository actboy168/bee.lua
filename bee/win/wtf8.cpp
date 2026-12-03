#include <bee/win/cwtf8.h>
#include <bee/win/wtf8.h>

namespace bee::wtf8 {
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

    std::string w2u(std::wstring_view wstr) noexcept {
        if (wstr.empty()) {
            return "";
        }
        std::string result(wstr.size() * 3, '\0');
        size_t len = result.size();
        wtf8_from_utf16(wstr.data(), wstr.size(), result.data(), &len);
        result.resize(len);
        return result;
    }
}
