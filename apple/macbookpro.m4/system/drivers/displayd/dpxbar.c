/* SPDX-License-Identifier: MIT */
/* Apple T8132 display crossbar: T602x map, T6030 route-on-select / clock-on-link. */
#include "dpxbar.h"
#include "m4_plat.h"
#include "utils.h"
#include <string.h>

#define T602X_FIFO_WR_DPTX_CLK_EN   0x000
#define T602X_FIFO_WR_N_CLK_EN      0x004
#define T602X_FIFO_WR_UNK_EN        0x008
#define T602X_RD_PCLK1              0x00c
#define T602X_RD_PCLK2              0x010
#define T602X_RD_GATE               0x014
#define T602X_RD_SELECT             0x018
#define T602X_OUT_PCLK1             0x01c
#define T602X_OUT_PCLK2             0x020
#define T602X_OUT_GATE              0x024
#define T602X_OUT_SELECT            0x028
#define T602X_DISPEXT_ENABLE        0x02c
#define T602X_MUX_SELECT            0x030
#define T602X_ATC_ENABLE            0x034
#define DPXBAR_SIZE                 0x4000u
#define DPPHY_SHIFT                 8u

static u64 g_base;
static u32 g_state = 0xffffffffu;
static int g_up;

static void dpxbar_mask(uintptr_t base, u32 off, u32 mask, u32 set) {
    uint32_t v = read32(base + off);
    write32(base + off, (v & ~mask) | set);
}
static void dpxbar_set(uintptr_t base, u32 off, u32 val) {
    dpxbar_mask(base, off, 0, val);
}
static void dpxbar_clear(uintptr_t base, u32 off, u32 val) {
    dpxbar_mask(base, off, val, 0);
}

int m4_dpxbar_set_dpphy_state(u64 base_phys, u32 state) {
    if (state > 8 || !base_phys)
        return -1;
    void* base = m4_map_mmio(base_phys, DPXBAR_SIZE);
    if (!base) {
        printf("dpxbar: mmio map failed\n");
        return -1;
    }
    if (g_up && g_base == base_phys && g_state != 0xffffffffu)
        (void)m4_dpxbar_link(false);
    g_base = base_phys;
    g_state = state;
    uintptr_t regs = (uintptr_t)base;
    /* T8132 uses the T6030 flow: selection routes, clocks stay off until link_up. */
    u32 mask = (0xfu << DPPHY_SHIFT) | (0xfu << (DPPHY_SHIFT + 12));
    u32 val = (state << DPPHY_SHIFT) | (state << (DPPHY_SHIFT + 12));
    dpxbar_mask(regs, T602X_MUX_SELECT, mask, val);
    printf("dpxbar: %llx dpphy route state %u (clocks on link)\n",
            (unsigned long long)base_phys, state);
    return 0;
}

int m4_dpxbar_link(bool up) {
    if (!g_base || g_state == 0xffffffffu)
        return 0;
    if (g_up == (up ? 1 : 0))
        return 0;
    void* base = m4_map_mmio(g_base, DPXBAR_SIZE);
    if (!base)
        return -1;
    uintptr_t regs = (uintptr_t)base;
    u32 state = g_state;
    u32 u = 1u << state;
    u32 d = 1u << DPPHY_SHIFT;
    bool pclk2 = (state & 1u) != 0; /* MUX_DPPHY ^ (state & 1) */
    u32 ps = pclk2 ? 3u : 1u;
    u32 rd = pclk2 ? T602X_RD_PCLK2 : T602X_RD_PCLK1;
    u32 out = pclk2 ? T602X_OUT_PCLK2 : T602X_OUT_PCLK1;
    if (up) {
        dpxbar_clear(regs, T602X_FIFO_WR_N_CLK_EN, u);
        dpxbar_clear(regs, T602X_RD_GATE, u);
        dpxbar_clear(regs, T602X_OUT_GATE, d);
        udelay(1);
        dpxbar_set(regs, T602X_FIFO_WR_UNK_EN, u);
        dpxbar_mask(regs, T602X_RD_SELECT, 3u << (2 * state), ps << (2 * state));
        dpxbar_mask(regs, T602X_OUT_SELECT, 3u << DPPHY_SHIFT, ps << DPPHY_SHIFT);
        dpxbar_set(regs, T602X_FIFO_WR_DPTX_CLK_EN, u);
        dpxbar_set(regs, rd, u);
        dpxbar_set(regs, out, d);
        dpxbar_set(regs, T602X_ATC_ENABLE, d);
        dpxbar_set(regs, T602X_DISPEXT_ENABLE, u);
    } else {
        dpxbar_clear(regs, T602X_DISPEXT_ENABLE, u);
        dpxbar_clear(regs, T602X_FIFO_WR_DPTX_CLK_EN, u);
        dpxbar_clear(regs, rd, u);
        dpxbar_clear(regs, out, d);
        udelay(1);
        dpxbar_clear(regs, T602X_FIFO_WR_UNK_EN, u);
        dpxbar_mask(regs, T602X_RD_SELECT, 3u << (2 * state), 0);
        dpxbar_mask(regs, T602X_OUT_SELECT, 3u << DPPHY_SHIFT, 0);
        dpxbar_set(regs, T602X_FIFO_WR_N_CLK_EN, u);
        dpxbar_set(regs, T602X_RD_GATE, u);
        dpxbar_set(regs, T602X_OUT_GATE, d);
    }
    g_up = up ? 1 : 0;
    printf("dpxbar: link %s state=%u\n", up ? "up" : "down", state);
    return 0;
}
