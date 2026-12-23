#include <bee/utility/dynarray.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            std::abort();                                                   \
        }                                                                   \
    } while (false)

namespace {
    struct entry {
        unsigned id;
        void* ptr;
    };

    void trivial() {
        using array = bee::dynarray<entry>;
        static_assert(std::is_trivial_v<entry>);
        static_assert(std::is_nothrow_constructible_v<array, size_t>);
        static_assert(std::is_nothrow_constructible_v<array, const entry*, size_t>);
        static_assert(std::is_nothrow_constructible_v<array, const std::vector<entry>&>);
        static_assert(!std::is_copy_constructible_v<array>);

        array zeros(3);
        for (auto& e : zeros) {
            CHECK(e.id == 0 && e.ptr == nullptr);
        }
        std::vector<entry> src = { { 1, &zeros }, { 2, nullptr }, { 3, nullptr } };
        bee::dynarray copy(src.data(), src.size());
        static_assert(std::is_same_v<decltype(copy), array>);
        const array other(src);
        src[0] = {};
        CHECK(copy[0].id == 1 && copy[0].ptr == &zeros);
        CHECK(other[0].id == 1 && other[0].ptr == &zeros);
        CHECK(other.rbegin()->id == 3 && other.rend() - other.rbegin() == 3);

        auto* data = copy.data();
        copy.resize(2);
        CHECK(copy.data() == data && copy.size() == 2 && copy.rbegin()->id == 2);
        auto* old = zeros.data();
        zeros = std::move(copy);
        CHECK(zeros.data() == data && copy.data() == old && copy.size() == 3);
        zeros.swap(zeros);
        CHECK(zeros.size() == 2 && zeros.release() == data);
        CHECK(zeros.empty() && zeros.begin() == zeros.end() && zeros.rbegin() == zeros.rend());
        delete[] data;

        const array from_null(nullptr, 0);
        CHECK(from_null.empty());
        const array empty(std::vector<entry>{});
        CHECK(empty.empty() && empty.rbegin() == empty.rend());
    }

    struct tracked {
        static inline int live = 0;
        static constexpr int limit = 3;
        int id;

        tracked() {
            if (live == limit) {
                throw limit;
            }
            id = ++live;
        }
        tracked(const tracked&) = delete;
        tracked& operator=(const tracked&) = delete;
        ~tracked() {
            --live;
        }
    };

    void lifetime() {
        using array = bee::dynarray<tracked>;
        static_assert(!std::is_move_constructible_v<tracked>);
        static_assert(!std::is_constructible_v<array, const tracked*, size_t>);
        static_assert(!std::is_constructible_v<array, const std::array<tracked, 3>&>);
        static_assert(std::is_nothrow_move_constructible_v<array>);
        static_assert(std::is_nothrow_move_assignable_v<array>);

        array a;
        CHECK(a.begin() == a.end() && a.rbegin() == a.rend());
        a = array(3);
        auto* data = a.data();
        array b(std::move(a));
        CHECK(a.empty() && a.data() == nullptr);
        CHECK(b.data() == data && tracked::live == 3);
        int expected = 3;
        for (auto it = b.rbegin(); it != b.rend(); ++it) {
            CHECK(it->id == expected--);
        }
        CHECK(expected == 0);
        b = array();
        CHECK(tracked::live == 0);
        auto* released = array(2).release();
        CHECK(tracked::live == 2);
        delete[] released;
    }

    void fixed_size() {
        using array = bee::dynarray<entry, 3>;
        static_assert(sizeof(array) == sizeof(entry*));
        static_assert(!std::is_constructible_v<array, size_t>);
        static_assert(!std::is_constructible_v<array, const entry*, size_t>);
        static_assert(!std::is_constructible_v<array, const std::vector<entry>&>);
        static_assert(!std::is_copy_constructible_v<array>);
        static_assert(std::is_nothrow_move_constructible_v<array>);
        static_assert(std::is_nothrow_move_assignable_v<array>);

        array a;
        CHECK(a.size() == 3 && a.end() - a.begin() == 3);
        for (const auto& e : a) {
            CHECK(e.id == 0 && e.ptr == nullptr);
        }
        a[2].id = 42;
        array b(std::move(a));
        CHECK(a.empty() && a.begin() == a.end());
        CHECK(b.size() == 3 && b.rbegin()->id == 42);
        auto* data = b.release();
        CHECK(b.empty() && b.data() == nullptr && b.rbegin() == b.rend());
        delete[] data;

        const bee::dynarray<entry, 0> empty;
        CHECK(empty.empty() && empty.begin() == empty.end());
    }

    void fixed_lifetime() {
        using array = bee::dynarray<tracked, 3>;
        static_assert(sizeof(array) == sizeof(tracked*));
        array a;
        auto* data = a.data();
        array b(std::move(a));
        CHECK(a.empty() && b.data() == data && tracked::live == 3);
        a = std::move(b);
        CHECK(b.empty() && a.data() == data && a[2].id == 3);
    }
}

int main() {
    trivial();
    lifetime();
    fixed_size();
    fixed_lifetime();
    CHECK(tracked::live == 0);
    try {
        bee::dynarray<tracked> a(4);
        CHECK(false);
    } catch (int n) {
        CHECK(n == 3 && tracked::live == 0);
    }
    try {
        bee::dynarray<tracked, 4> a;
        CHECK(false);
    } catch (int n) {
        CHECK(n == 3 && tracked::live == 0);
    }
    std::puts("dynarray: OK");
    return 0;
}
