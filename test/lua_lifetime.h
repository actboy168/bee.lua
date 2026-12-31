#pragma once

#include <cstdio>
#include <cstdlib>

static void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "Lua lifetime test failed at line %d\n", line);
        std::abort();
    }
}

#define CHECK(e) check((e), __LINE__)

struct owner {
    static inline int alive = 0;
    owner() { ++alive; }
    owner(const owner&) = delete;
    ~owner() { --alive; }
};
