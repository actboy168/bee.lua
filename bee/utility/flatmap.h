#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace bee {
    template <typename T>
    struct flatmap_hash {
        size_t operator()(const T& v) const noexcept(std::is_nothrow_invocable_v<std::hash<T>, const T&>) {
            if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
                return mix(static_cast<uint64_t>(v));
            } else if constexpr (std::is_pointer_v<T>) {
                return mix(reinterpret_cast<uintptr_t>(v));
            } else {
                return std::hash<T> {}(v);
            }
        }

    private:
        static size_t mix(uint64_t x) noexcept {
            x ^= x >> 33U;
            x *= UINT64_C(0xff51afd7ed558ccd);
            x ^= x >> 33U;
            x *= UINT64_C(0xc4ceb9fe1a85ec53);
            x ^= x >> 33U;
            return static_cast<size_t>(x);
        }
    };

    namespace detail {
        // The bucket's probe distance tracks the lifetime of both members.
        template <typename T>
        struct flatmap_value {
            union {
                T obj;
            };
            flatmap_value() noexcept {}
            ~flatmap_value() noexcept {}
        };

        template <>
        struct flatmap_value<void> {};
    }

    // Robin Hood hashing with backward-shift deletion. Insertion and erasure
    // may relocate other entries even when the table does not grow.
    template <typename Key, typename T, typename KeyHash = flatmap_hash<Key>, typename KeyEqual = std::equal_to<Key>>
    class flatmap
        : public KeyHash
        , public KeyEqual {
        static constexpr bool is_set    = std::is_void_v<T>;
        static constexpr bool safe_hash = std::is_nothrow_invocable_v<const KeyHash&, const Key&>;
        static_assert(std::is_nothrow_move_constructible_v<Key>);
        static_assert(is_set || std::is_nothrow_move_constructible_v<T>);

    public:
        using key_type    = Key;
        using mapped_type = T;

        struct bucket : detail::flatmap_value<T> {
            union {
                Key key;
            };
            uint32_t dib = 0;  // One-based distance from home. Zero means empty.

            bucket() noexcept {}
            bucket(const bucket&)            = delete;
            bucket& operator=(const bucket&) = delete;

            ~bucket() noexcept {
                reset();
            }

            void reset() noexcept {
                if (dib) {
                    key.~Key();
                    if constexpr (!is_set) {
                        this->obj.~T();
                    }
                    dib = 0;
                }
            }

            template <typename... Args>
            void init(const Key& k, Args&&... args) {
                Key copy(k);
                if constexpr (!is_set) {
                    ::new (static_cast<void*>(std::addressof(this->obj))) T(std::forward<Args>(args)...);
                } else {
                    static_assert(sizeof...(Args) == 0);
                }
                ::new (static_cast<void*>(std::addressof(key))) Key(std::move(copy));
                dib = 1;
            }

            // The destination is empty. Moving cannot throw once a cluster
            // has been opened for insertion or deletion.
            void take(bucket& src, uint32_t distance) noexcept {
                ::new (static_cast<void*>(std::addressof(key))) Key(std::move(src.key));
                if constexpr (!is_set) {
                    ::new (static_cast<void*>(std::addressof(this->obj))) T(std::move(src.obj));
                }
                dib = distance;
                src.reset();
            }
        };

        struct rawdata {
            struct {
                size_t mask    = 0;
                size_t maxsize = 0;
                size_t size    = 0;
            } h;
            bucket* buckets = nullptr;
        };

        flatmap() = default;
        explicit flatmap(KeyHash hash, KeyEqual equal = {})
            : KeyHash(std::move(hash))
            , KeyEqual(std::move(equal)) {
        }

        flatmap(const flatmap&)            = delete;
        flatmap& operator=(const flatmap&) = delete;

        flatmap(flatmap&& rhs) noexcept(std::is_nothrow_move_constructible_v<KeyHash> && std::is_nothrow_move_constructible_v<KeyEqual>)
            : KeyHash(std::move(static_cast<KeyHash&>(rhs)))
            , KeyEqual(std::move(static_cast<KeyEqual&>(rhs)))
            , data(std::exchange(rhs.data, {})) {
        }

        flatmap& operator=(flatmap&& rhs) noexcept(std::is_nothrow_move_assignable_v<KeyHash> && std::is_nothrow_move_assignable_v<KeyEqual>) {
            if (this != &rhs) {
                clear();
                KeyHash::operator=(std::move(static_cast<KeyHash&>(rhs)));
                KeyEqual::operator=(std::move(static_cast<KeyEqual&>(rhs)));
                data = std::exchange(rhs.data, {});
            }
            return *this;
        }

        ~flatmap() noexcept {
            delete[] data.buckets;
        }

        [[nodiscard]] const rawdata& toraw() const noexcept {
            return data;
        }

        [[nodiscard]] rawdata& toraw() noexcept {
            return data;
        }

        [[nodiscard]] size_t size() const noexcept {
            return data.h.size;
        }

        [[nodiscard]] bool empty() const noexcept {
            return size() == 0;
        }

        [[nodiscard]] bool contains(const Key& key) const {
            return find_bucket(key) != nullptr;
        }

        [[nodiscard]] auto find(const Key& key) const {
            const auto* b = find_bucket(key);
            if constexpr (is_set) {
                return b ? std::addressof(b->key) : nullptr;
            } else {
                return b ? std::addressof(b->obj) : nullptr;
            }
        }

        [[nodiscard]] auto find(const Key& key) {
            if constexpr (is_set) {
                return std::as_const(*this).find(key);
            } else {
                return const_cast<T*>(std::as_const(*this).find(key));
            }
        }

        // The flag is true for an existing key. On insertion construct the
        // value from args, or value-initialize it when args is empty.
        template <typename... Args>
        auto find_or_insert(const Key& key, Args&&... args) {
            auto [found, b] = emplace(key, std::forward<Args>(args)...);
            if constexpr (is_set) {
                return found;
            } else {
                return std::make_tuple(found, std::addressof(b->obj));
            }
        }

        template <typename... Args>
        bool insert(const Key& key, Args&&... args) {
            return !emplace(key, std::forward<Args>(args)...).first;
        }

        template <typename U>
        void insert_or_assign(const Key& key, U&& value) {
            auto [found, b] = emplace(key, std::forward<U>(value));
            if (found) {
                b->obj = std::forward<U>(value);
            }
        }

        bool erase(const Key& key) {
            return erase_if(key, [](const auto&) { return true; });
        }

        // On a hit, pass the mapped value (or the const key for a set) to
        // pred before moving any entries. Do not modify the table in pred.
        template <typename Predicate>
        bool erase_if(const Key& key, Predicate&& pred) {
            if (empty()) {
                return false;
            }
            auto [slot, dib] = locate(key, hash_key(key));
            if (dib != 0) {
                return false;
            }
            auto* buckets = data.buckets;
            if constexpr (is_set) {
                if (!pred(std::as_const(buckets[slot].key))) {
                    return false;
                }
            } else if (!pred(buckets[slot].obj)) {
                return false;
            }
            buckets[slot].reset();
            size_t next = (slot + 1) & data.h.mask;
            while (buckets[next].dib > 1) {
                buckets[slot].take(buckets[next], buckets[next].dib - 1);
                slot = next;
                next = (next + 1) & data.h.mask;
            }
            --data.h.size;
            return true;
        }

        void clear() noexcept {
            delete[] data.buckets;
            data = {};
        }

        void reserve(size_t n) {
            if (n > data.h.maxsize) {
                rehash(n);
            }
        }

        void rehash(size_t n) {
            if (n < size()) {
                n = size();
            }
            size_t slots = 8;
            while (max_size_for(slots) < n) {
                constexpr size_t max_slots = (std::numeric_limits<size_t>::max)() / sizeof(bucket);
                if (slots > max_slots / 2 || slots > UINT32_MAX / 2) {
                    throw std::overflow_error("flatmap overflow");
                }
                slots *= 2;
            }
            if (slots == data.h.mask + 1) {
                return;
            }

            // If hashing can throw, finish it before moving any live object.
            std::unique_ptr<size_t[]> hashes;
            if constexpr (!safe_hash) {
                hashes.reset(new size_t[size()]);
                size_t j = 0;
                for (size_t i = 0; j < size(); ++i) {
                    if (data.buckets[i].dib) {
                        hashes[j++] = hash_key(data.buckets[i].key);
                    }
                }
            }

            rawdata next { { slots - 1, max_size_for(slots), size() }, new bucket[slots] };
            for (size_t i = 0, j = 0; j < size(); ++i) {
                auto& src = data.buckets[i];
                if (!src.dib) {
                    continue;
                }
                size_t hash;
                if constexpr (safe_hash) {
                    hash = hash_key(src.key);
                } else {
                    hash = hashes[j];
                }
                place(next, insertion_point(next, hash), src);
                ++j;
            }
            delete[] data.buckets;
            data = next;
        }

        template <bool Const>
        class basic_iterator {
            using map_type = std::conditional_t<Const, const flatmap, flatmap>;
            map_type* map;
            size_t index;

            void skip_empty() noexcept {
                while (index <= map->data.h.mask && !map->data.buckets[index].dib) {
                    ++index;
                }
            }

        public:
            basic_iterator(map_type& m, size_t n) noexcept
                : map(&m)
                , index(m.empty() ? m.data.h.mask + 1 : n) {
                skip_empty();
            }

            bool operator==(const basic_iterator& rhs) const noexcept {
                return map == rhs.map && index == rhs.index;
            }
            bool operator!=(const basic_iterator& rhs) const noexcept {
                return !(*this == rhs);
            }
            basic_iterator& operator++() noexcept {
                ++index;
                skip_empty();
                return *this;
            }
            decltype(auto) operator*() const noexcept {
                const auto& k = map->data.buckets[index].key;
                if constexpr (is_set) {
                    return (k);
                } else {
                    using ref = std::conditional_t<Const, const T&, T&>;
                    return std::pair<const Key&, ref>(k, map->data.buckets[index].obj);
                }
            }
        };

        using iterator       = basic_iterator<false>;
        using const_iterator = basic_iterator<true>;

        [[nodiscard]] iterator begin() noexcept {
            return { *this, 0 };
        }
        [[nodiscard]] iterator end() noexcept {
            return { *this, data.h.mask + 1 };
        }
        [[nodiscard]] const_iterator begin() const noexcept {
            return { *this, 0 };
        }
        [[nodiscard]] const_iterator end() const noexcept {
            return { *this, data.h.mask + 1 };
        }

    private:
        rawdata data;

        size_t hash_key(const Key& key) const noexcept(safe_hash) {
            return KeyHash::operator()(key);
        }

        static size_t max_size_for(size_t slots) noexcept {
            // An 80% load factor without multiplying the slot count.
            return slots - (slots + 4) / 5;
        }

        struct position {
            size_t slot;
            uint32_t dib;  // Zero denotes a hit, otherwise the insertion distance.
        };

        position locate(const Key& key, size_t hash) const {
            size_t slot  = hash & data.h.mask;
            uint32_t dib = 1;
            while (dib <= data.buckets[slot].dib) {
                if (dib == data.buckets[slot].dib && KeyEqual::operator()(key, data.buckets[slot].key)) {
                    return { slot, 0 };
                }
                slot = (slot + 1) & data.h.mask;
                ++dib;
            }
            return { slot, dib };
        }

        const bucket* find_bucket(const Key& key) const {
            if (empty()) {
                return nullptr;
            }
            auto [slot, dib] = locate(key, hash_key(key));
            return dib ? nullptr : &data.buckets[slot];
        }

        // During rehash the key is known to be absent.
        static position insertion_point(const rawdata& table, size_t hash) noexcept {
            size_t slot  = hash & table.h.mask;
            uint32_t dib = 1;
            while (dib <= table.buckets[slot].dib) {
                slot = (slot + 1) & table.h.mask;
                ++dib;
            }
            return { slot, dib };
        }

        static void place(rawdata& table, position pos, bucket& value) noexcept {
            // Shift the suffix one slot towards the next hole, keeping keys
            // in home-slot order even when the cluster wraps around.
            auto* buckets     = table.buckets;
            const size_t mask = table.h.mask;
            size_t hole       = pos.slot;
            while (buckets[hole].dib) {
                hole = (hole + 1) & mask;
            }
            while (hole != pos.slot) {
                const size_t prev = (hole - 1) & mask;
                buckets[hole].take(buckets[prev], buckets[prev].dib + 1);
                hole = prev;
            }
            buckets[pos.slot].take(value, pos.dib);
        }

        template <typename... Args>
        std::pair<bool, bucket*> emplace(const Key& key, Args&&... args) {
            const size_t hash = hash_key(key);
            auto pos          = empty() ? position { hash & data.h.mask, 1 } : locate(key, hash);
            if (pos.dib == 0) {
                return { true, &data.buckets[pos.slot] };
            }
            // The arguments can refer to entries in this table.
            bucket value;
            value.init(key, std::forward<Args>(args)...);
            if (size() == data.h.maxsize) {
                reserve(size() + 1);
                pos = insertion_point(data, hash);
            }
            place(data, pos, value);
            ++data.h.size;
            return { false, &data.buckets[pos.slot] };
        }
    };

    template <typename Key, typename KeyHash = flatmap_hash<Key>, typename KeyEqual = std::equal_to<Key>>
    using flatset = flatmap<Key, void, KeyHash, KeyEqual>;
}
