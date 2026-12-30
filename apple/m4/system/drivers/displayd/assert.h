/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_ASSERT_H
#define DISPLAYD_ASSERT_H
#include "utils.h"
#define assert(expr) do { \
    if (!(expr)) { \
        printf("displayd: assertion failed %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)
#endif
