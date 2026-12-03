#include <bee/win/cwtf8.h>
#include <bee/win/wtf8.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

    size_t failures       = 0;
    long long byte_checks = 0;
    long long wide_checks = 0;

    void dump_bytes(const char* s, size_t n) {
        std::fprintf(stderr, "  bytes:");
        for (size_t i = 0; i < n; ++i) {
            std::fprintf(stderr, " %02X", (uint8_t)s[i]);
        }
        std::fprintf(stderr, "\n");
    }

    void fail_bytes(const char* s, size_t n, const char* what) {
        ++failures;
        if (failures <= 20) {
            std::fprintf(stderr, "FAIL (%s)\n", what);
            dump_bytes(s, n);
        }
    }

    void fail_wide(const wchar_t* s, size_t n, const char* what) {
        ++failures;
        if (failures <= 20) {
            std::fprintf(stderr, "FAIL (%s)\n  wide:", what);
            for (size_t i = 0; i < n; ++i) {
                std::fprintf(stderr, " %04X", (unsigned)s[i]);
            }
            std::fprintf(stderr, "\n");
        }
    }

    uint8_t ref_decode_one(const char* src, size_t src_len, uint32_t* code_point) {
        if (src_len == 0) {
            return 0;
        }
        uint8_t b1 = src[0];
        if (b1 <= 0x7F) {
            *code_point = b1;
            return 1;
        }
        if (b1 < 0xC2 || b1 > 0xF4) {
            return 0;
        }
        const size_t needed = (b1 <= 0xDF) ? 2 : (b1 <= 0xEF) ? 3
                                                              : 4;
        if (src_len < needed) {
            return 0;
        }
        uint32_t cp = b1;
        uint8_t b2  = src[1];
        if ((b2 & 0xC0) != 0x80) {
            return 0;
        }
        cp = (cp << 6) | (b2 & 0x3F);
        if (b1 <= 0xDF) {
            *code_point = 0x7FF & cp;
            return 2;
        }

        uint8_t b3 = src[2];
        if ((b3 & 0xC0) != 0x80) {
            return 0;
        }
        cp = (cp << 6) | (b3 & 0x3F);
        if (b1 <= 0xEF) {
            cp &= 0xFFFF;
            if (cp < 0x800) {
                return 0;
            }
            *code_point = cp;
            return 3;
        }

        uint8_t b4 = src[3];
        if ((b4 & 0xC0) != 0x80) {
            return 0;
        }
        cp = (cp << 6) | (b4 & 0x3F);
        cp &= 0x1FFFFF;
        if (cp < 0x10000) {
            return 0;
        }
        if (cp <= 0x10FFFF) {
            *code_point = cp;
            return 4;
        }
        return 0;
    }

    size_t ref_decode(const char* s, size_t n, wchar_t* out, bool* ok) {
        size_t outn = 0;
        for (size_t i = 0; i < n;) {
            uint32_t cp = 0;
            uint8_t k   = ref_decode_one(s + i, n - i, &cp);
            if (k == 0) {
                *ok = false;
                return 0;
            }
            if (cp > 0xFFFF) {
                uint32_t v = cp - 0x10000;
                if (out) {
                    out[outn]     = (wchar_t)(0xD800 + (v >> 10));
                    out[outn + 1] = (wchar_t)(0xDC00 + (v & 0x3FF));
                }
                outn += 2;
            } else {
                if (out) {
                    out[outn] = (wchar_t)cp;
                }
                outn += 1;
            }
            i += k;
        }
        *ok = true;
        return outn;
    }

    namespace idfa {

        enum State : uint8_t {
            ACC = 0,
            S1_2,
            S1_3,
            S2_3,
            S1_4,
            S2_4,
            S3_4,
            E0,
            F0,
            F4,
            ERR,
        };

        uint8_t trans[10][12];

        uint8_t byte_class(uint8_t b) {
            if (b <= 0x7F) return 0;
            if (b <= 0x8F) return 1;
            if (b <= 0x9F) return 2;
            if (b <= 0xBF) return 3;
            if (b <= 0xC1) return 4;
            if (b <= 0xDF) return 5;
            if (b == 0xE0) return 6;
            if (b <= 0xEF) return 7;
            if (b == 0xF0) return 8;
            if (b <= 0xF3) return 9;
            if (b == 0xF4) return 10;
            return 11;
        }

        void init() {
            for (int s = 0; s < 10; ++s) {
                for (int c = 0; c < 12; ++c) {
                    trans[s][c] = ERR;
                }
            }
            trans[ACC][0]  = ACC;
            trans[ACC][5]  = S1_2;
            trans[ACC][6]  = E0;
            trans[ACC][7]  = S1_3;
            trans[ACC][8]  = F0;
            trans[ACC][9]  = S1_4;
            trans[ACC][10] = F4;
            for (int c = 1; c <= 3; ++c) {
                trans[S1_2][c] = ACC;
                trans[S1_3][c] = S2_3;
                trans[S2_3][c] = ACC;
                trans[S1_4][c] = S2_4;
                trans[S2_4][c] = S3_4;
                trans[S3_4][c] = ACC;
            }
            trans[E0][3] = S2_3;
            trans[F0][2] = S2_4;
            trans[F0][3] = S2_4;
            trans[F4][1] = S2_4;
        }

        bool accept(const char* s, size_t n) {
            uint8_t state = ACC;
            for (size_t i = 0; i < n; ++i) {
                state = trans[state][byte_class((uint8_t)s[i])];
                if (state == ERR) {
                    return false;
                }
            }
            return state == ACC;
        }

    }

    void check_bytes(const char* s, size_t n, bool with_u2w) {
        ++byte_checks;
        if (failures > 100) {
            return;
        }
        if (n > 128) {
            fail_bytes(s, n, "test buffer too small");
            return;
        }

        wchar_t refbuf[128];
        wchar_t probuf[128];
        bool ok     = false;
        size_t refn = ref_decode(s, n, refbuf, &ok);

        if (idfa::accept(s, n) != ok) {
            fail_bytes(s, n, "independent DFA");
        }

        size_t probn = n;
        bool perr    = wtf8_to_utf16(s, n, probuf, &probn);
        if (ok) {
            if (!perr) {
                fail_bytes(s, n, "wtf8_to_utf16 error");
            } else if (probn != refn) {
                fail_bytes(s, n, "wtf8_to_utf16 length");
            } else if (refn != 0 && std::memcmp(probuf, refbuf, refn * sizeof(wchar_t)) != 0) {
                fail_bytes(s, n, "wtf8_to_utf16 data");
            }
        } else if (perr || probn != 0) {
            fail_bytes(s, n, "wtf8_to_utf16 (invalid)");
        }

        if (with_u2w) {
            auto got = bee::wtf8::u2w(std::string_view(s, n));
            if (ok) {
                if (!got || got->size() != refn || (refn != 0 && std::memcmp(got->data(), refbuf, refn * sizeof(wchar_t)) != 0)) {
                    fail_bytes(s, n, "u2w");
                }
            } else if (got) {
                fail_bytes(s, n, "u2w (invalid)");
            }
        }
    }

    void capacity_cases() {
        const std::vector<std::string> valid = {
            std::string("hello"),
            std::string("\xE4\xB8\xAD\xE6\x96\x87"),
            std::string("\xF0\x9F\x98\x80"),
        };
        for (const auto& s : valid) {
            size_t n = s.size();
            wchar_t buf[128];
            size_t len = n;
            if (!wtf8_to_utf16(s.data(), n, buf, &len) || len > n) {
                fail_bytes(s.data(), n, "wtf8_to_utf16 capacity");
            }
        }

        {
            const char bad[] = "\xFF";
            wchar_t buf[8];
            size_t len = 8;
            if (wtf8_to_utf16(bad, 1, buf, &len) || len != 0) {
                fail_bytes(bad, 1, "wtf8_to_utf16 invalid");
            }
        }

        {
            wchar_t src[]         = { L'A', (wchar_t)0x4E2D, (wchar_t)0xD83D, (wchar_t)0xDE00 };
            size_t src_len        = sizeof(src) / sizeof(src[0]);
            size_t required       = src_len * 3;
            const size_t expected = 1 + 3 + 4;
            char buf[32];
            size_t len = required;
            wtf8_from_utf16(src, src_len, buf, &len);
            if (len != expected) {
                fail_wide(src, src_len, "wtf8_from_utf16 length");
            }
        }
    }

    void check_wide(const wchar_t* w, size_t n) {
        ++wide_checks;
        if (failures > 100) {
            return;
        }
        std::wstring_view ws(w, n);
        std::string got = bee::wtf8::w2u(ws);

        std::vector<wchar_t> decoded(got.size() ? got.size() : 1);
        bool ok            = false;
        size_t decoded_len = ref_decode(got.data(), got.size(), decoded.data(), &ok);
        if (!ok || decoded_len != n || (n != 0 && std::memcmp(decoded.data(), w, n * sizeof(wchar_t)) != 0)) {
            fail_wide(w, n, "w2u via ref_decode");
            return;
        }

        auto roundtrip = bee::wtf8::u2w(std::string_view(got.data(), got.size()));
        if (!roundtrip || *roundtrip != std::wstring(ws)) {
            fail_wide(w, n, "u2w(w2u(w)) roundtrip");
        }
    }

    std::string bytes(std::initializer_list<int> values) {
        std::string s;
        for (int v : values) {
            s.push_back((char)(uint8_t)v);
        }
        return s;
    }

    void directed_cases() {
        const std::vector<std::string> cases = {
            {},
            bytes({ 0x00 }),
            bytes({ 0x7F }),
            bytes({ 0x80 }),
            bytes({ 0xBF }),
            bytes({ 0xC0, 0x80 }),
            bytes({ 0xC1, 0xBF }),
            bytes({ 0xC2 }),
            bytes({ 0xC2, 0x80 }),
            bytes({ 0xC2, 0xBF }),
            bytes({ 0xDF, 0xBF }),
            bytes({ 0xE0, 0x80, 0x80 }),
            bytes({ 0xE0, 0x9F, 0xBF }),
            bytes({ 0xE0, 0xA0 }),
            bytes({ 0xE0, 0xA0, 0x80 }),
            bytes({ 0xE1, 0x80, 0x80 }),
            bytes({ 0xED, 0x80, 0x80 }),
            bytes({ 0xED, 0xA0 }),
            bytes({ 0xED, 0xA0, 0x80 }),
            bytes({ 0xED, 0xBF, 0xBF }),
            bytes({ 0xEF, 0xBF, 0xBF }),
            bytes({ 0xF0, 0x80, 0x80, 0x80 }),
            bytes({ 0xF0, 0x8F, 0xBF, 0xBF }),
            bytes({ 0xF0, 0x90 }),
            bytes({ 0xF0, 0x90, 0x80, 0x80 }),
            bytes({ 0xF4, 0x8F, 0xBF, 0xBF }),
            bytes({ 0xF4, 0x90, 0x80, 0x80 }),
            bytes({ 0xF5, 0x80, 0x80, 0x80 }),
            bytes({ 0xFF }),
            bytes({ 0xE1, 0x80, 0xED, 0xA0, 0x80 }),
            bytes({ 0xED, 0xA0, 0x80, 0xED, 0xB0, 0x80 }),
            bytes({ 0xE4, 0xB8, 0xAD, 0xE6, 0x96, 0x87 }),
            std::string("hello"),
            std::string("C:\\foo\\bar"),
        };
        for (const auto& s : cases) {
            check_bytes(s.data(), s.size(), true);
        }
    }

    void exhaustive_1_to_3() {
        check_bytes("", 0, true);
        char s[3];
        for (int a = 0; a < 256; ++a) {
            s[0] = (char)a;
            check_bytes(s, 1, true);
        }
        std::printf("  1-byte done\n");
        for (int a = 0; a < 256; ++a) {
            for (int b = 0; b < 256; ++b) {
                s[0] = (char)a;
                s[1] = (char)b;
                check_bytes(s, 2, true);
            }
        }
        std::printf("  2-byte done\n");
        for (int a = 0; a < 256; ++a) {
            s[0] = (char)a;
            for (int b = 0; b < 256; ++b) {
                s[1] = (char)b;
                for (int c = 0; c < 256; ++c) {
                    s[2] = (char)c;
                    check_bytes(s, 3, false);
                }
            }
        }
        std::printf("  3-byte done\n");
    }

    void exhaustive_4byte_leads() {
        char s[4];
        for (int lead = 0xF0; lead <= 0xF4; ++lead) {
            s[0] = (char)lead;
            for (int b = 0; b < 256; ++b) {
                s[1] = (char)b;
                for (int c = 0; c < 256; ++c) {
                    s[2] = (char)c;
                    for (int d = 0; d < 256; ++d) {
                        s[3] = (char)d;
                        check_bytes(s, 4, false);
                    }
                }
            }
            std::printf("  lead %02X done\n", lead);
        }
    }

    uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

    uint64_t next_rand() {
        rng_state ^= rng_state << 13;
        rng_state ^= rng_state >> 7;
        rng_state ^= rng_state << 17;
        return rng_state;
    }

    void random_byte_fuzz() {
        char s[8];
        for (int iter = 0; iter < 5000000; ++iter) {
            size_t n = (size_t)(next_rand() % 9);
            for (size_t i = 0; i < n; ++i) {
                s[i] = (char)(next_rand() & 0xFF);
            }
            check_bytes(s, n, (iter % 4096) == 0);
        }
        std::printf("  random bytes done\n");
    }

    void valid_corpus_fuzz() {
        const char* pieces[] = {
            "\x00",
            "\x41",
            "\x7F",
            "\xC2\x80",
            "\xDF\xBF",
            "\xE0\xA0\x80",
            "\xE4\xB8\xAD",
            "\xED\xA0\x80",
            "\xED\xBF\xBF",
            "\xEF\xBF\xBF",
            "\xF0\x90\x80\x80",
            "\xF4\x8F\xBF\xBF",
        };
        const size_t sizes[]     = { 1, 1, 1, 2, 2, 3, 3, 3, 3, 3, 4, 4 };
        constexpr size_t kPieces = sizeof(pieces) / sizeof(pieces[0]);

        char s[64];
        for (int iter = 0; iter < 1000000; ++iter) {
            size_t n  = 0;
            int count = 1 + (int)(next_rand() % 8);
            for (int k = 0; k < count; ++k) {
                size_t idx = (size_t)(next_rand() % kPieces);
                std::memcpy(s + n, pieces[idx], sizes[idx]);
                n += sizes[idx];
            }
            check_bytes(s, n, (iter % 4096) == 0);
        }
        std::printf("  valid corpus done\n");
    }

    void wide_cases() {
        const std::vector<std::wstring> cases = {
            L"",
            L"hello",
            std::wstring(1, (wchar_t)0x0000),
            std::wstring(1, (wchar_t)0x0041),
            std::wstring(1, (wchar_t)0x07FF),
            std::wstring(1, (wchar_t)0x0800),
            std::wstring(1, (wchar_t)0xD800),
            std::wstring(1, (wchar_t)0xDBFF),
            std::wstring(1, (wchar_t)0xDC00),
            std::wstring(1, (wchar_t)0xDFFF),
            std::wstring(1, (wchar_t)0xFFFF),
            std::wstring { (wchar_t)0xD800, (wchar_t)0xDC00 },
            std::wstring { (wchar_t)0xDBFF, (wchar_t)0xDFFF },
            std::wstring { (wchar_t)0xD800, (wchar_t)0x0041 },
            std::wstring { (wchar_t)0xDC00, (wchar_t)0xD800 },
            std::wstring { (wchar_t)'A', (wchar_t)0xD800, (wchar_t)0xDC00, (wchar_t)'B' },
            std::wstring { (wchar_t)0xD800, (wchar_t)0xD800, (wchar_t)0xDC00 },
        };
        for (const auto& w : cases) {
            check_wide(w.data(), w.size());
        }

        for (uint32_t v = 0; v <= 0xFFFF; ++v) {
            wchar_t w = (wchar_t)v;
            check_wide(&w, 1);
        }
        std::printf("  single UTF-16 units done\n");
    }

    void random_wide_fuzz() {
        wchar_t w[8];
        for (int iter = 0; iter < 1000000; ++iter) {
            size_t n = (size_t)(next_rand() % 9);
            for (size_t i = 0; i < n; ++i) {
                w[i] = (wchar_t)(next_rand() & 0xFFFF);
            }
            check_wide(w, n);
        }
        std::printf("  random wide done\n");
    }

}
int main() {
    idfa::init();

    std::printf("directed byte cases...\n");
    directed_cases();
    std::printf("capacity cases...\n");
    capacity_cases();
    std::printf("exhaustive 1..3 bytes...\n");
    exhaustive_1_to_3();
    std::printf("exhaustive 4-byte F0..F4...\n");
    exhaustive_4byte_leads();
    std::printf("random byte fuzz...\n");
    random_byte_fuzz();
    std::printf("valid corpus fuzz...\n");
    valid_corpus_fuzz();

    std::printf("wide cases...\n");
    wide_cases();
    std::printf("random wide fuzz...\n");
    random_wide_fuzz();

    if (failures != 0) {
        std::fprintf(stderr, "FAILED: %zu failure(s); %lld byte checks, %lld wide checks\n", failures, byte_checks, wide_checks);
        return 1;
    }
    std::printf("PASS: %lld byte checks, %lld wide checks\n", byte_checks, wide_checks);
    return 0;
}
