#pragma once

#include <cstdlib>
#include <new>

// Replaces the global operator new to count this thread's allocations. Include it in one file of a test.
inline thread_local size_t allocations = 0;

// Out of line, or GCC pairs the malloc and free it sees through with the wrong operators.
[[gnu::noinline]] void *operator new(size_t size) {
    ++allocations;
    if (void *memory = std::malloc(size)) {
        return memory;
    }
    throw std::bad_alloc();
}

// std::stable_sort allocates with this one. The library's own would not match the delete below.
[[gnu::noinline]] void *operator new(size_t size, const std::nothrow_t &) noexcept {
    ++allocations;
    return std::malloc(size);
}

[[gnu::noinline]] void operator delete(void *memory) noexcept {
    std::free(memory);
}

[[gnu::noinline]] void operator delete(void *memory, size_t) noexcept {
    std::free(memory);
}
