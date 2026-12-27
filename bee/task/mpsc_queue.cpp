#include <bee/task/mpsc_queue.h>
#include <bee/thread/lock.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

namespace bee::task {

    constexpr size_t kBlockSize = 64 * 1024;

    struct mpsc_queue::block {
        block *next = nullptr;
        size_t size = 0;

        char *data() noexcept {
            return reinterpret_cast<char *>(this + 1);
        }

        void append(std::string_view record) noexcept {
            std::memcpy(data() + size, record.data(), record.size());
            size += record.size();
        }

        static block *create(size_t capacity) noexcept {
            if (capacity > SIZE_MAX - sizeof(block))
                return nullptr;
            void *p = std::malloc(sizeof(block) + capacity);
            return p ? new (p) block : nullptr;
        }
    };

    bool
    mpsc_queue::try_push(std::string_view record) noexcept {
        if (record.empty())
            return true;

        // Copy large records before taking the producer lock.
        block *b = nullptr;
        if (record.size() > kBlockSize) {
            b = block::create(record.size());
            if (!b)
                return false;
            b->append(record);
        }
        bool wake;
        {
            const bee::lock_guard guard(lock_);
            assert(!closed_);
            if (!b) {
                if (tail_ && tail_->size <= kBlockSize - record.size()) {
                    tail_->append(record);
                    return true;
                }
                b = spare_ ? std::exchange(spare_, nullptr) : block::create(kBlockSize);
                if (!b)
                    return false;
                b->append(record);
            }
            if (tail_)
                tail_->next = b;
            else
                head_ = b;
            tail_ = b;
            wake  = std::exchange(waiting_, false);
        }
        if (wake)
            ready_.release();
        return true;
    }

    bool
    mpsc_queue::wait_pop(std::string_view &data) noexcept {
        block *previous = current_;
        for (;;) {
            bool done;
            {
                const bee::lock_guard guard(lock_);
                // Keep one regular block for reuse.
                if (previous && previous->size <= kBlockSize && !spare_) {
                    *previous = {};
                    spare_    = previous;
                    previous  = nullptr;
                }
                current_ = head_;
                if (current_) {
                    head_ = current_->next;
                    if (!head_)
                        tail_ = nullptr;
                }
                done     = current_ || closed_;
                waiting_ = !done;
            }
            if (previous)
                std::free(previous);
            if (done) {
                data = current_ ? std::string_view { current_->data(), current_->size } : std::string_view {};
                return current_ != nullptr;
            }
            previous = nullptr;
            ready_.acquire();
        }
    }

    void
    mpsc_queue::close() noexcept {
        bool wake;
        {
            const bee::lock_guard guard(lock_);
            closed_ = true;
            wake    = std::exchange(waiting_, false);
        }
        if (wake)
            ready_.release();
    }

    mpsc_queue::~mpsc_queue() noexcept {
        std::free(spare_);
        std::free(current_);
        while (head_) {
            auto *b = head_;
            head_   = b->next;
            std::free(b);
        }
    }

}  // namespace bee::task
