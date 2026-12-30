#pragma once

#include <cstdio>

// A test that reports every failure and exits with their number.
inline int failures = 0;

#define CHECK(condition)                                                                                     \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            ++failures;                                                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                             \
        }                                                                                                    \
    } while (false)
