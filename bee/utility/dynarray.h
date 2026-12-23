#pragma once

#include <cassert>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

// clang-format off
namespace bee {
    namespace detail {
        inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

        template <class T, size_t N>
        struct dynarray_storage {
            std::unique_ptr<T[]> data;
        };

        template <class T>
        struct dynarray_storage<T, dynamic_extent> {
            std::unique_ptr<T[]> data;
            size_t size = 0;
        };
    }

    template <class T, size_t N = detail::dynamic_extent>
    class dynarray {
        static constexpr bool dynamic = N == detail::dynamic_extent;

    public:
        typedef       T                               value_type;
        typedef       T&                              reference;
        typedef const T&                              const_reference;
        typedef       T*                              pointer;
        typedef const T*                              const_pointer;
        typedef       T*                              iterator;
        typedef const T*                              const_iterator;
        typedef std::reverse_iterator<iterator>       reverse_iterator;
        typedef std::reverse_iterator<const_iterator> const_reverse_iterator;
        typedef size_t                                size_type;
        typedef ptrdiff_t                             difference_type;

        dynarray() noexcept(dynamic || std::is_trivial_v<value_type>) {
            if constexpr (!dynamic && N != 0) {
                storage_.data = std::make_unique<value_type[]>(N);
            }
        }
        template <bool Dynamic = dynamic, std::enable_if_t<Dynamic, int> = 0>
        dynarray(size_type size) noexcept(std::is_trivial_v<value_type>)
            : storage_{std::make_unique<value_type[]>(size), size}
        {}
        // The copy fills the entire buffer, so it needs no prior zero-initialization.
        template <class U = value_type, std::enable_if_t<dynamic && std::is_trivial_v<U>, int> = 0>
        dynarray(const value_type* data, size_type size) noexcept
            : storage_{std::unique_ptr<value_type[]>(new value_type[size]), size} {
            if (size != 0) {
                std::memcpy(storage_.data.get(), data, sizeof(value_type) * size);
            }
        }
        template <class Vec, std::enable_if_t<dynamic && std::is_trivial_v<value_type> &&
                                              std::is_same_v<typename Vec::value_type, value_type>, int> = 0>
        dynarray(Vec const& vec) noexcept
            : dynarray(vec.data(), vec.size())
        {}
        dynarray(const dynarray&) = delete;
        dynarray& operator=(const dynarray&) = delete;
        dynarray(dynarray&& right) noexcept {
            swap(right);
        }
        dynarray& operator=(dynarray&& right) noexcept {
            swap(right);
            return *this;
        }
        void swap(dynarray& right) noexcept {
            storage_.data.swap(right.storage_.data);
            if constexpr (dynamic) {
                std::swap(storage_.size, right.storage_.size);
            }
        }
        void resize(size_t size) noexcept {
            // Shrinking changes only the logical size. delete[] owns the entire array.
            static_assert(dynamic && std::is_trivially_destructible_v<value_type>);
            assert(size <= storage_.size);
            storage_.size = size;
        }
        pointer release() noexcept {
            if constexpr (dynamic) {
                storage_.size = 0;
            }
            return storage_.data.release();
        }
        size_type size() const noexcept {
            if constexpr (dynamic) {
                return storage_.size;
            } else {
                // Moving or releasing the buffer leaves an empty array.
                return storage_.data ? N : 0;
            }
        }
        bool                   empty()                 const noexcept { return size() == 0; }
        pointer                data()                        noexcept { return storage_.data.get(); }
        const_pointer          data()                  const noexcept { return storage_.data.get(); }
        const_iterator         begin()                 const noexcept { return data(); }
        iterator               begin()                       noexcept { return data(); }
        const_iterator         end()                   const noexcept { return data() + size(); }
        iterator               end()                         noexcept { return data() + size(); }
        const_reverse_iterator rbegin()                const noexcept { return const_reverse_iterator(end()); }
        reverse_iterator       rbegin()                      noexcept { return reverse_iterator(end()); }
        const_reverse_iterator rend()                  const noexcept { return const_reverse_iterator(begin()); }
        reverse_iterator       rend()                        noexcept { return reverse_iterator(begin()); }
        const_reference        operator[](size_type i) const noexcept { assert(i < size()); return storage_.data[i]; }
        reference              operator[](size_type i)       noexcept { assert(i < size()); return storage_.data[i]; }

    private:
        detail::dynarray_storage<T, N> storage_;
    };

    template <class T>
    dynarray(const T*, size_t) -> dynarray<T>;
}
