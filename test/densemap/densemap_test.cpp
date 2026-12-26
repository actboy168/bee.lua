#include <bee/utility/densemap.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <type_traits>
#include <unordered_map>
#include <utility>

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            std::abort();                                                   \
        }                                                                   \
    } while (false)

namespace {
    struct constant_hash {
        size_t operator()(unsigned) const noexcept {
            return SIZE_MAX;
        }
    };

    void collisions() {
        // The cluster wraps at the last bucket on every resize.
        bee::densemap<unsigned, unsigned, UINT_MAX, constant_hash> m;
        CHECK(m.empty() && !m.find(0));
        CHECK(!m.find_or_insert(UINT_MAX, 1).value && m.empty());
        CHECK(m.reserve(6));
        for (unsigned i = 0; i < 512; ++i) {
            auto [found, p] = m.find_or_insert(i, i * 7);
            CHECK(!found && p && *p == i * 7);
            auto [again, q] = m.find_or_insert(i, 123);
            CHECK(again && p == q && *q == i * 7);
            CHECK(m.size() == i + 1 && !m.find(i + 1));
        }
        CHECK(!m.reserve(SIZE_MAX));
        const auto& c = m;
        CHECK(c.size() == 512 && !c.find(UINT_MAX));
        for (unsigned i = 0; i < 512; ++i)
            CHECK(c.find(i) && *c.find(i) == i * 7);
        m.clear();
        CHECK(m.empty() && !m.find(0));
        CHECK(m.find_or_insert(0, 42).value && *m.find(0) == 42);
    }

    void ownership() {
        enum class id {
            zero,
            one,
            unused,
        };
        using map = bee::densemap<id, int, id::unused>;
        static_assert(!std::is_copy_constructible_v<map> && !std::is_copy_assignable_v<map>);
        map a;
        CHECK(a.reserve(128));
        auto* first = a.find_or_insert(id::zero, 42).value;
        CHECK(first && *first == 42);
        map b(std::move(a));
        CHECK(a.empty() && !a.find(id::zero) && b.find(id::zero) == first);
        CHECK(a.find_or_insert(id::one, -1).value && *a.find(id::one) == -1);
        a = std::move(b);
        CHECK(b.empty() && !b.find(id::zero) && a.find(id::zero) == first && !a.find(id::one));
        CHECK(b.find_or_insert(id::one).value && *b.find(id::one) == 0);
    }

    void inline_storage() {
        using map = bee::densemap<const void*, unsigned>;
        map overflow;
        map::buffer<8> m;
        static_assert(std::is_trivially_destructible_v<decltype(m)>);
        char keys[1024];
        unsigned calls = 0;
        auto acquire   = [&]() -> map& {
            ++calls;
            return overflow;
        };
        CHECK(!m.find_or_insert(nullptr, 0, acquire).value);
        for (unsigned i = 0; i < sizeof(keys); ++i) {
            auto [found, p] = m.find_or_insert(keys + i, i, acquire);
            CHECK(!found && p && *p == i && m.size() == i + 1);
            CHECK(m.find(keys + i) == p && !m.find(nullptr));
            auto [again, q] = m.find_or_insert(keys, 1, acquire);
            CHECK(again && q && *q == 0);
            CHECK(calls == (i < 8 ? 0u : 1u));
        }
        CHECK(overflow.size() == m.size());
        for (unsigned i = 0; i < sizeof(keys); ++i)
            CHECK(overflow.find(keys + i) && *overflow.find(keys + i) == i);
    }

    void retry_overflow() {
        using map = bee::densemap<int, int>;
        map backing;
        map::buffer<1> m;
        auto acquire = [&]() -> map& { return backing; };
        CHECK(backing.find_or_insert(1, 10).value);
        CHECK(m.find_or_insert(2, 20, acquire).value);
        CHECK(!m.find_or_insert(3, 30, acquire).value);
        CHECK(m.size() == 1 && *m.find(2) == 20 && !m.find(3));
        CHECK(backing.size() == 1 && *backing.find(1) == 10);
        backing.clear();
        CHECK(m.find_or_insert(3, 30, acquire).value);
        CHECK(m.size() == 2 && *m.find(2) == 20 && *m.find(3) == 30);
    }

    void differential() {
        std::mt19937 rng(12345);
        bee::densemap<int, int, -1> m;
        std::unordered_map<int, int> ref;
        for (int i = 0; i < 50000; ++i) {
            const int k      = rng() % 8192;
            auto [it, added] = ref.try_emplace(k, i);
            auto [found, p]  = m.find_or_insert(k, i);
            CHECK(found == !added && p && *p == it->second && m.size() == ref.size());
            if (i % 7 == 0)
                *p = it->second = -i;
            if (i % 1000 == 0)
                CHECK(m.reserve(rng() % 16384));
        }
        for (const auto& [k, v] : ref)
            CHECK(m.find(k) && *m.find(k) == v);
    }
}

int main() {
    collisions();
    ownership();
    inline_storage();
    retry_overflow();
    differential();
    std::puts("densemap: OK");
}
