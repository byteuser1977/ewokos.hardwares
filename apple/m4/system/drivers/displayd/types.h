/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_TYPES_H
#define DISPLAYD_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

#define PACKED __attribute__((packed))
#define __packed __attribute__((packed))
#define UNUSED(x) ((void)(x))

#ifndef BIT
#define BIT(n) (1ULL << (n))
#endif
#ifndef GENMASK
#define GENMASK(h, l) (((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#endif
#ifndef FIELD_PREP
#define FIELD_PREP(mask, val) ((((u64)(val)) << __builtin_ctzll((u64)(mask))) & (u64)(mask))
#endif
#ifndef FIELD_GET
#define FIELD_GET(mask, val) ((((u64)(val)) & (u64)(mask)) >> __builtin_ctzll((u64)(mask)))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#endif
