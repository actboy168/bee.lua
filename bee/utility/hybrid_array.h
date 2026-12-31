#pragma once

#include <cassert>
#include <cstddef>
#include <memory>

namespace bee {
    template <typename T, size_t N, typename Pointer = std::unique_ptr<T[]>>
    struct hybrid_array {
        explicit hybrid_array(size_t n) noexcept
            : hybrid_array(n, [](size_t size) { return std::unique_ptr<T[]>(new T[size]); }) {}
        template <typename Allocate>
        hybrid_array(size_t n, Allocate allocate)
            : m_ptr(n > N ? allocate(n) : nullptr)
            , m_size(n) {}
        hybrid_array(const hybrid_array&)            = delete;
        hybrid_array& operator=(const hybrid_array&) = delete;

        const T* data() const noexcept {
            return m_ptr ? &m_ptr[0] : m_data;
        }
        T* data() noexcept {
            return m_ptr ? &m_ptr[0] : m_data;
        }
        size_t size() const noexcept {
            return m_size;
        }
        const T& operator[](size_t n) const noexcept {
            assert(n < m_size);
            return data()[n];
        }
        T& operator[](size_t n) noexcept {
            assert(n < m_size);
            return data()[n];
        }

    private:
        T m_data[N];
        Pointer m_ptr;
        size_t m_size;
    };
}
