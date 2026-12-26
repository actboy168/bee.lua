#pragma once

#include <bee/utility/hash.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

// Keep the buffer and the backing map on a single lookup path in MSVC.
#if defined(_MSC_VER)
#    define BEE_DENSEMAP_INLINE __forceinline
#else
#    define BEE_DENSEMAP_INLINE inline
#endif

namespace bee {
    // Linear probing without per-entry metadata or individual erasure. EmptyKey
    // is reserved. Only growth and clear invalidate pointers to stored values.
    template <typename Key, typename T, Key EmptyKey = Key {}, typename KeyHash = bee::hash<Key>>
    class densemap {
        static_assert(std::is_integral_v<Key> || std::is_enum_v<Key> || std::is_pointer_v<Key>);
        static_assert(std::is_trivial_v<T> && std::is_trivially_copyable_v<T>);
        static_assert(std::is_nothrow_invocable_r_v<size_t, const KeyHash&, Key>);

        struct entry {
            Key key;
            T value;
        };

    public:
        using key_type    = Key;
        using mapped_type = T;

        // As in flatmap, found means the old value was kept. A null value
        // reports a reserved key or allocation failure without changing the map.
        struct result {
            bool found = false;
            T* value   = nullptr;
        };

        densemap() = default;
        explicit densemap(KeyHash hash) noexcept(std::is_nothrow_move_constructible_v<KeyHash>)
            : hash(std::move(hash)) {}

        densemap(densemap&& rhs) noexcept(std::is_nothrow_move_constructible_v<KeyHash>)
            : hash(std::move(rhs.hash))
            , data(std::exchange(rhs.data, {})) {}

        densemap& operator=(densemap&& rhs) noexcept(std::is_nothrow_move_assignable_v<KeyHash>) {
            if (this != &rhs) {
                hash = std::move(rhs.hash);
                data = std::exchange(rhs.data, {});
            }
            return *this;
        }

        [[nodiscard]] size_t size() const noexcept {
            return data.count;
        }

        [[nodiscard]] bool empty() const noexcept {
            return data.count == 0;
        }

        [[nodiscard]] const T* find(Key key) const noexcept {
            if (!data.count || key == EmptyKey)
                return nullptr;
            const auto& slot = locate(key);
            return slot.key == key ? std::addressof(slot.value) : nullptr;
        }

        [[nodiscard]] T* find(Key key) noexcept {
            return const_cast<T*>(std::as_const(*this).find(key));
        }

        [[nodiscard]] BEE_DENSEMAP_INLINE result find_or_insert(Key key, T value = {}) noexcept {
            if (key == EmptyKey)
                return {};
            if (data.entries) {
                auto& slot = locate(key);
                if (slot.key == key)
                    return { true, std::addressof(slot.value) };
                if (data.count < data.limit)
                    return insert(slot, key, value);
            }
            if (!reserve(data.count + 1))
                return {};
            return insert(locate(key), key, value);
        }

        [[nodiscard]] bool reserve(size_t n) noexcept {
            if (n <= data.limit)
                return true;
            // Leave roughly one third of the slots empty to keep probes short.
            size_t capacity = data.entries ? data.mask + 1 : 4;
            do {
                if (capacity > PTRDIFF_MAX / sizeof(entry) / 2)
                    return false;
                capacity *= 2;
            } while (capacity - capacity / 3 < n);

            auto* next = new (std::nothrow) entry[capacity];
            if (!next)
                return false;
            for (size_t i = 0; i < capacity; ++i)
                next[i].key = EmptyKey;
            auto old              = std::move(data.entries);
            const size_t old_size = old ? data.mask + 1 : 0;
            data.entries.reset(next);
            data.mask  = capacity - 1;
            data.limit = capacity - capacity / 3;
            for (size_t i = 0; i < old_size; ++i) {
                if (old[i].key != EmptyKey)
                    locate(old[i].key) = old[i];
            }
            return true;
        }

        void clear() noexcept {
            data = {};
        }

        // Keep the first N entries inline. On the first overflow, acquire()
        // supplies an empty map, which must stay in place while in use.
        template <size_t N>
        class buffer {
        public:
            buffer()                         = default;
            buffer(const buffer&)            = delete;
            buffer& operator=(const buffer&) = delete;

            [[nodiscard]] size_t size() const noexcept {
                return overflow ? overflow->size() : count;
            }

            [[nodiscard]] const T* find(Key key) const noexcept {
                if (overflow)
                    return overflow->find(key);
                for (size_t i = 0; i < count; ++i) {
                    if (local[i].key == key)
                        return std::addressof(local[i].value);
                }
                return nullptr;
            }

            [[nodiscard]] T* find(Key key) noexcept {
                return const_cast<T*>(std::as_const(*this).find(key));
            }

            template <typename Acquire>
            [[nodiscard]] BEE_DENSEMAP_INLINE result find_or_insert(Key key, T value, Acquire&& acquire) {
                if (overflow)
                    return overflow->find_or_insert(key, value);
                if (key == EmptyKey)
                    return {};
                if (auto* old = find(key))
                    return { true, old };
                if (count < N) {
                    auto& slot = local[count++];
                    slot       = { key, value };
                    return { false, std::addressof(slot.value) };
                }
                return grow(std::forward<Acquire>(acquire)(), key, value);
            }

        private:
            result grow(densemap& map, Key key, T value) noexcept {
                if (!map.empty() || !map.reserve(N + 1))
                    return {};
                for (const auto& e : local)
                    map.locate(e.key) = e;
                map.data.count = N;
                overflow       = &map;
                return map.insert(map.locate(key), key, value);
            }

            static_assert(N > 0);
            entry local[N];
            size_t count       = 0;
            densemap* overflow = nullptr;
        };

    private:
        entry& locate(Key key) const noexcept {
            size_t i = hash(key) & data.mask;
            while (data.entries[i].key != EmptyKey && data.entries[i].key != key)
                i = (i + 1) & data.mask;
            return data.entries[i];
        }

        result insert(entry& slot, Key key, T value) noexcept {
            slot = { key, value };
            ++data.count;
            return { false, std::addressof(slot.value) };
        }

        KeyHash hash {};
        struct {
            std::unique_ptr<entry[]> entries;
            size_t mask  = 0;
            size_t limit = 0;
            size_t count = 0;
        } data;
    };
}

#undef BEE_DENSEMAP_INLINE
