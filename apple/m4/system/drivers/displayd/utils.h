/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_UTILS_H
#define DISPLAYD_UTILS_H

#include "types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

#define SZ_4K   0x1000ULL
#define SZ_16K  0x4000ULL
#define SZ_32K  0x8000ULL
#define SZ_64K  0x10000ULL
#define SZ_1M   0x100000ULL
#define SZ_16M  0x1000000ULL
#define SZ_32M  0x2000000ULL
#define SZ_1G   0x40000000ULL
#define USEC_PER_SEC 1000000ULL

#ifndef ALIGN_DOWN
#define ALIGN_DOWN(x, a) ((u64)(x) & ~((u64)(a) - 1ULL))
#endif
#ifndef ALIGN_UP
#define ALIGN_UP(x, a) ((((u64)(x)) + ((u64)(a) - 1ULL)) & ~((u64)(a) - 1ULL))
#endif
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif

static inline u64 m4_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000ULL + (u64)ts.tv_nsec / 1000ULL;
}

static inline u64 timeout_calculate(u32 usec) {
    return m4_time_us() + (u64)usec;
}

static inline bool timeout_expired(u64 deadline) {
    return m4_time_us() > deadline;
}

static inline void udelay(u32 us) { usleep(us); }
static inline void mdelay(u32 ms) { usleep((useconds_t)ms * 1000u); }

static inline u32 read32(uintptr_t addr) {
    return *(volatile u32*)addr;
}
static inline void write32(uintptr_t addr, u32 val) {
    *(volatile u32*)addr = val;
}
static inline u64 read64(uintptr_t addr) {
    return *(volatile u64*)addr;
}
static inline void write64(uintptr_t addr, u64 val) {
    *(volatile u64*)addr = val;
}
static inline void mask32(uintptr_t addr, u32 mask, u32 set) {
    u32 v = read32(addr);
    write32(addr, (v & ~mask) | set);
}
static inline void set32(uintptr_t addr, u32 set) {
    u32 v = read32(addr);
    write32(addr, v | set);
}
static inline void clear32(uintptr_t addr, u32 clear) {
    u32 v = read32(addr);
    write32(addr, v & ~clear);
}
static inline bool poll32(uintptr_t addr, u32 mask, u32 val, u32 delay_usec) {
    u64 deadline = timeout_calculate(delay_usec);
    do {
        if ((read32(addr) & mask) == val)
            return false;
        usleep(1);
    } while (!timeout_expired(deadline));
    return true;
}
static inline void dma_mb(void) { __asm__ volatile("dmb sy" ::: "memory"); }
static inline void dma_wmb(void) { __asm__ volatile("dmb ishst" ::: "memory"); }
static inline void dma_rmb(void) { __asm__ volatile("dmb ishld" ::: "memory"); }

static inline void debug_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
static inline void hexdump(const void* data, size_t len) {
    const u8* p = (const u8*)data;
    for (size_t i = 0; i < len && i < 64; i++)
        printf("%02x%s", p[i], (i & 15) == 15 ? "\n" : " ");
    printf("\n");
}
#define dprintf(...) do { } while (0)
void m4_logf(const char* fmt, ...);
#define printf m4_logf
#define panic(fmt, ...) do { \
    printf("PANIC: " fmt, ##__VA_ARGS__); \
    exit(1); \
} while (0)

static inline void mmio_dummy(void) { }

#endif
