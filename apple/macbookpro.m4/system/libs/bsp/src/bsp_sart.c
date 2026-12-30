/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Apple T8132 SART v3 (compatible apple,t8132-sart).
 *   CONFIG(i) 0x00 + 4*i : flags (0xff = allow)
 *   PADDR(i)  0x40 + 4*i : physical address >> 12
 *   SIZE(i)   0x80 + 4*i : size >> 12
 * Entries already programmed by the bootloader are preserved.
 */
#include <bsp/bsp_sart.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <stdint.h>
#include <stdbool.h>

#define SART_PHYS        0x485c50000ULL
#define SART_SIZE        0x10000u
#define SART_VA          0x53900000ULL
#define SART_MAX_ENTRIES 16u
#define SART_FLAGS_ALLOW 0xffu
#define SART_SHIFT       12u
#define SART_SIZE_MAX    ((1ULL << 30) - 1ULL)

static volatile uint32_t* _sart;
static uint32_t _used;
static uint32_t _protected;

static inline uint32_t sart_rd(uint32_t off) {
    return _sart[off >> 2];
}
static inline void sart_wr(uint32_t off, uint32_t v) {
    _sart[off >> 2] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

int bsp_sart_init(void) {
    if (_sart != NULL)
        return 0;
    if (syscall3(SYS_MEM_MAP, SART_VA, SART_PHYS, SART_SIZE) != SART_VA) {
        slog("bsp_sart: register map failed\n");
        return -1;
    }
    _sart = (volatile uint32_t*)(uintptr_t)SART_VA;
    _used = 0;
    _protected = 0;
    for (uint32_t i = 0; i < SART_MAX_ENTRIES; i++) {
        uint32_t cfg = sart_rd(i * 4u);
        if (cfg != 0)
            _protected |= 1u << i;
    }
    slog("bsp_sart: ready protected=0x%x\n", _protected);
    return 0;
}

static int sart_set_entry(uint32_t index, uint32_t flags, uint64_t paddr,
        size_t size) {
    if ((paddr & ((1ULL << SART_SHIFT) - 1u)) != 0 ||
            (size & ((1ULL << SART_SHIFT) - 1u)) != 0)
        return -1;
    uint64_t pa = paddr >> SART_SHIFT;
    uint64_t sz = size >> SART_SHIFT;
    if (pa > 0xffffffffULL || sz > SART_SIZE_MAX)
        return -1;
    sart_wr(0x40u + index * 4u, (uint32_t)pa);
    sart_wr(0x80u + index * 4u, (uint32_t)sz);
    sart_wr(index * 4u, flags);
    return 0;
}

bool bsp_sart_add_allowed_region(uint64_t paddr, size_t size) {
    if (_sart == NULL || size == 0)
        return false;
    for (uint32_t i = 0; i < SART_MAX_ENTRIES; i++) {
        uint32_t bit = 1u << i;
        if (_protected & bit)
            continue;
        if (_used & bit)
            continue;
        if (sart_set_entry(i, SART_FLAGS_ALLOW, paddr, size) != 0)
            return false;
        _used |= bit;
        return true;
    }
    slog("bsp_sart: no free entries for paddr=%llx size=0x%zx\n",
            (unsigned long long)paddr, size);
    return false;
}

bool bsp_sart_remove_allowed_region(uint64_t paddr, size_t size) {
    if (_sart == NULL)
        return false;
    uint32_t want_pa = (uint32_t)(paddr >> SART_SHIFT);
    uint32_t want_sz = (uint32_t)(size >> SART_SHIFT);
    for (uint32_t i = 0; i < SART_MAX_ENTRIES; i++) {
        uint32_t bit = 1u << i;
        if (_protected & bit)
            continue;
        if (sart_rd(0x40u + i * 4u) != want_pa ||
                sart_rd(0x80u + i * 4u) != want_sz)
            continue;
        sart_set_entry(i, 0, 0, 0);
        _used &= ~bit;
        return true;
    }
    return false;
}
