#include <bee/thread/lock.h>
#include <bee/thread/mutex.h>
#include <bee/thread/simplethread.h>
#include <bee/thread/spinlock.h>

#include <cstdio>
#include <cstdlib>
#include <type_traits>

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            std::abort();                                                   \
        }                                                                   \
    } while (false)

template <class Mutex>
static void test_lock() {
    static_assert(!std::is_copy_constructible_v<bee::lock_guard<Mutex>>);
    static_assert(!std::is_move_constructible_v<bee::lock_guard<Mutex>>);
    static_assert(!std::is_copy_constructible_v<bee::try_lock_guard<Mutex>>);
    static_assert(!std::is_move_constructible_v<bee::try_lock_guard<Mutex>>);
    static_assert(!std::is_copy_assignable_v<bee::try_lock_guard<Mutex>>);
    static_assert(!std::is_move_assignable_v<bee::try_lock_guard<Mutex>>);

    struct shared {
        Mutex mutex;
        bee::atomic_semaphore ready { 0 };
        int value = 0;
    } data;
    bee::thread_handle thread;
    {
        const bee::try_lock_guard guard(data.mutex);
        CHECK(guard);
        thread = bee::thread_create([](void* ud) noexcept {
            auto& s = *static_cast<shared*>(ud);
            // A failed attempt must leave the other thread's lock held.
            for (int i = 0; i < 2; ++i) {
                const bee::try_lock_guard attempt(s.mutex);
                CHECK(!attempt);
            }
            s.ready.release();
            const bee::lock_guard acquired(s.mutex);
            CHECK(s.value == 1);
            ++s.value;
        }, &data);
        CHECK(thread);
        data.ready.acquire();
        data.value = 1;
    }
    bee::thread_wait(thread);
    CHECK(data.value == 2);

    const bee::try_lock_guard again(data.mutex);
    CHECK(again);
}

int main() {
    test_lock<bee::spinlock>();
    test_lock<bee::mutex>();
}
