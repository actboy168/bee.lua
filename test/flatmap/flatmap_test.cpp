#include <bee/utility/flatmap.h>

#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <unordered_map>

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
            return 7;
        }
    };

    void collisions() {
        bee::flatmap<unsigned, unsigned, constant_hash> m;
        CHECK(m.empty() && !m.find(1) && !m.erase(1));
        m.reserve(6);
        for (unsigned i = 0; i < 6; ++i) {
            CHECK(m.insert(i, i + 1));
        }
        auto* before = m.find(0);
        CHECK(!m.insert(0, 99) && m.find(0) == before && *before == 1);
        for (unsigned i = 6; i < 512; ++i) {
            CHECK(m.insert(i, i + 1));
        }
        for (unsigned i = 0; i < 512; i += 2) {
            CHECK(m.erase(i));
            CHECK(!m.erase(i));
        }
        m.rehash(0);
        CHECK(m.size() == 256);
        for (unsigned i = 0; i < 512; ++i) {
            CHECK(m.contains(i) == (i % 2 != 0));
            if (i % 2) {
                CHECK(*m.find(i) == i + 1);
            }
        }
        try {
            m.reserve((std::numeric_limits<size_t>::max)());
            CHECK(false);
        } catch (const std::overflow_error&) {
        }
        CHECK(m.size() == 256 && *m.find(511) == 512);
    }

    void conditional_erase() {
        struct counting_hash {
            unsigned& calls;
            size_t operator()(unsigned) const noexcept {
                ++calls;
                return 7;  // Force a cluster across the end of the array.
            }
        };
        unsigned hashes = 0, calls = 0;
        bee::flatmap<unsigned, unsigned, counting_hash> m(counting_hash { hashes });
        auto matches = [&](unsigned& value) {
            ++calls;
            return value == 10;
        };
        CHECK(!m.erase_if(1, matches) && calls == 0);
        CHECK(m.insert(1, 10) && m.insert(2, 20) && m.insert(3, 30));
        CHECK(!m.erase_if(4, matches) && calls == 0);
        CHECK(!m.erase_if(2, matches) && calls == 1);
        CHECK(m.size() == 3 && *m.find(2) == 20);
        hashes = 0;
        CHECK(m.erase_if(1, matches) && calls == 2 && hashes == 1);
        CHECK(m.size() == 2 && !m.contains(1) && *m.find(2) == 20 && *m.find(3) == 30);

        bee::flatset<unsigned> s;
        CHECK(s.insert(1));
        CHECK(s.erase_if(1, [](auto& key) {
            static_assert(std::is_same_v<decltype(key), const unsigned&>);
            return key == 1;
        }));
        CHECK(s.empty());
    }

    struct alignas(64) tracked {
        static inline int live = 0;
        int value;
        explicit tracked(int n)
            : value(n) {
            if (n < 0) {
                throw std::runtime_error("construction failed");
            }
            ++live;
        }
        tracked(tracked&& rhs) noexcept
            : value(std::exchange(rhs.value, -1)) {
            ++live;
        }
        ~tracked() {
            --live;
        }
    };

    void lifetime() {
        bee::flatmap<unsigned, tracked> m;
        for (unsigned i = 0; i < 1000; ++i) {
            auto [found, value] = m.find_or_insert(i, int(i));
            CHECK(!found && value->value == int(i));
            CHECK(reinterpret_cast<uintptr_t>(value) % alignof(tracked) == 0);
            CHECK(tracked::live == int(m.size()));
        }
        auto [found, value] = m.find_or_insert(10, -1);
        CHECK(found && value->value == 10);
        try {
            m.find_or_insert(1001, -1);
            CHECK(false);
        } catch (const std::runtime_error&) {
        }
        CHECK(!m.contains(1001) && tracked::live == 1000);
        for (auto [key, obj] : m) {
            CHECK(obj.value == int(key));
            ++obj.value;
        }
        const auto& view = m;
        static_assert(std::is_same_v<decltype(view.find(1)), const tracked*>);
        for (auto [key, obj] : view) {
            static_assert(std::is_same_v<decltype(obj), const tracked&>);
            CHECK(obj.value == int(key) + 1);
        }
        for (unsigned i = 0; i < 1000; i += 2) {
            CHECK(m.erase(i));
        }
        CHECK(tracked::live == 500);
        auto moved = std::move(m);
        CHECK(m.empty() && m.begin() == m.end() && m.insert(1, 9));
        m = std::move(moved);
        CHECK(moved.empty() && m.size() == 500 && tracked::live == 500);
        m.clear();
        CHECK(tracked::live == 0 && m.insert(1, 2));
    }

    struct salted_hash {
        unsigned salt;
        size_t operator()(const std::string& key) const noexcept {
            return std::hash<std::string> {}(key) ^ salt;
        }
    };

    void keys() {
        bee::flatset<std::string, salted_hash> a(salted_hash { 3 });
        bee::flatset<std::string, salted_hash> b(salted_hash { 5 });
        for (unsigned i = 0; i < 256; ++i) {
            CHECK(a.insert(std::to_string(i) + std::string(64, 'x')));
        }
        CHECK(b.insert("other"));
        std::swap(a, b);
        CHECK(a.contains("other") && b.size() == 256);
        for (const auto& k : b) {
            CHECK(b.contains(k));
        }
        bee::flatmap<double, std::string> v;
        CHECK(v.insert(-0.0, "zero"));
        CHECK(!v.insert(0.0, "duplicate"));
        const auto [found, ptr] = v.find_or_insert(1.0);
        CHECK(!found && ptr->empty());
        for (int i = 2; i <= 16; ++i) {
            CHECK(v.insert(i, *v.find(0.0)));
        }
        CHECK(*v.find(16.0) == "zero");
    }

    void failed_rehash() {
        struct throwing_hash {
            bool& fail;
            size_t operator()(unsigned key) const {
                if (fail && key == 3) {
                    throw std::runtime_error("hash failed");
                }
                return key;
            }
        };
        bool fail = false;
        bee::flatmap<unsigned, tracked, throwing_hash> m(throwing_hash { fail });
        for (unsigned i = 0; i < 6; ++i) {
            CHECK(m.insert(i, int(i)));
        }
        fail = true;
        try {
            m.insert(6, 6);
            CHECK(false);
        } catch (const std::runtime_error&) {
        }
        fail = false;
        CHECK(m.size() == 6 && tracked::live == 6);
        for (unsigned i = 0; i < 6; ++i) {
            CHECK(m.find(i) && m.find(i)->value == int(i));
        }
        CHECK(m.insert(6, 6));
    }

    void differential() {
        bee::flatmap<unsigned, unsigned> m;
        bee::flatset<unsigned> s;
        std::unordered_map<unsigned, unsigned> ref;
        std::mt19937 rng(123456);
        for (unsigned step = 1; step <= 100000; ++step) {
            const unsigned k = rng() % 4096;
            switch (rng() % 5) {
            case 0:
            case 1: {
                const bool inserted = ref.emplace(k, step).second;
                CHECK(m.insert(k, step) == inserted);
                CHECK(s.insert(k) == inserted);
                break;
            }
            case 2:
                ref[k] = step;
                m.insert_or_assign(k, step);
                s.insert(k);
                break;
            case 3: {
                const bool erased = ref.erase(k) != 0;
                CHECK(m.erase(k) == erased);
                CHECK(s.erase(k) == erased);
                break;
            }
            case 4: {
                auto [it, added]  = ref.try_emplace(k);
                auto [found, ptr] = m.find_or_insert(k);
                CHECK(found == !added && *ptr == it->second);
                CHECK(s.find_or_insert(k) == found);
                break;
            }
            }
            CHECK(m.size() == ref.size() && s.size() == ref.size());
            if (step % 1000 == 0) {
                m.rehash(rng() % 8192);
                s.reserve(rng() % 8192);
                for (const auto& [key, value] : ref) {
                    CHECK(s.contains(key) && m.find(key) && *m.find(key) == value);
                }
                size_t count = 0;
                for (auto key : s) {
                    CHECK(ref.count(key) == 1);
                    ++count;
                }
                CHECK(count == ref.size());
            }
        }
    }
}

int main() {
    collisions();
    conditional_erase();
    lifetime();
    CHECK(tracked::live == 0);
    failed_rehash();
    CHECK(tracked::live == 0);
    keys();
    differential();
    std::puts("flatmap: OK");
}
