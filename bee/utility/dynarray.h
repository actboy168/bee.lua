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
    template <class T>
    class dynarray {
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

        dynarray() noexcept = default;
        dynarray(size_type size) noexcept(std::is_trivial_v<value_type>)
            : data_(std::make_unique<value_type[]>(size))
            , size_(size)
        {}
        // The copy fills the entire buffer, so it needs no prior zero-initialization.
        template <class U = value_type, std::enable_if_t<std::is_trivial_v<U>, int> = 0>
        dynarray(const value_type* data, size_type size) noexcept
            : data_(new value_type[size])
            , size_(size) {
            if (size != 0) {
                std::memcpy(data_.get(), data, sizeof(value_type) * size);
            }
        }
        template <class Vec, std::enable_if_t<std::is_trivial_v<value_type> &&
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
            data_.swap(right.data_);
            std::swap(size_, right.size_);
        }
        void resize(size_t size) noexcept {
            // Shrinking changes only the logical size. delete[] owns the entire array.
            static_assert(std::is_trivially_destructible_v<value_type>);
            assert(size <= size_);
            size_ = size;
        }
        pointer release() noexcept {
            size_ = 0;
            return data_.release();
        }
        bool                   empty()                 const noexcept { return size_ == 0; }
        pointer                data()                        noexcept { return data_.get(); }
        const_pointer          data()                  const noexcept { return data_.get(); }
        size_type              size()                  const noexcept { return size_; }
        const_iterator         begin()                 const noexcept { return data(); }
        iterator               begin()                       noexcept { return data(); }
        const_iterator         end()                   const noexcept { return data() + size(); }
        iterator               end()                         noexcept { return data() + size(); }
        const_reverse_iterator rbegin()                const noexcept { return const_reverse_iterator(end()); }
        reverse_iterator       rbegin()                      noexcept { return reverse_iterator(end()); }
        const_reverse_iterator rend()                  const noexcept { return const_reverse_iterator(begin()); }
        reverse_iterator       rend()                        noexcept { return reverse_iterator(begin()); }
        const_reference        operator[](size_type i) const noexcept { assert(i < size_); return data_[i]; }
        reference              operator[](size_type i)       noexcept { assert(i < size_); return data_[i]; }

    private:
        std::unique_ptr<value_type[]>  data_;
        size_type                      size_ = 0;
    };

    template <class T>
    dynarray(const T*, size_t) -> dynarray<T>;
}
