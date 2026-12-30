/* SPDX-License-Identifier: GPL-2.0-only */
#include "camcc.h"
#include "cam_hw.h"
#include <ewoksys/klog.h>
#include <unistd.h>

#define RCG_CMD 0x0U
#define RCG_CFG 0x4U
#define RCG_M 0x8U
#define RCG_N 0xcU
#define RCG_D 0x10U
#define CMD_UPDATE (1U << 0)
#define CMD_ROOT_EN (1U << 1)
#define CMD_ROOT_OFF (1U << 31)
#define CFG_SRC_SEL_SHIFT 8
#define CFG_MODE_DUAL_EDGE (0x2U << 12)

#define BRANCH_EN (1U << 0)
#define BRANCH_OFF (1U << 31)
#define BRANCH_FSM_SHIFT 28
#define BRANCH_FSM_ON 2U

#define GDSC_SW_COLLAPSE (1U << 0)
#define GDSC_RETAIN_PERIPH (1U << 13)
#define GDSC_RETAIN_MEM (1U << 14)
#define GDSC_RETAIN_FF (1U << 11)
#define GDSC_PWR_ON (1U << 31)

/* PLL MODE bits (offset + 0). */
#define PLL_OUTCTRL (1U << 0)
#define PLL_BYPASSNL (1U << 1)
#define PLL_RESET_N (1U << 2)
#define PLL_VOTE_FSM_ENA (1U << 20)
#define PLL_RUN 0x1U
#define PLL_STANDBY 0x0U
#define PLL_LOCK_DET (1U << 31)
#define LUCID_OUT_MASK 0x7U
#define LUCID_ENABLE_VOTE_RUN (1U << 21)
#define ZONDA_OUT_MASK 0xfU
#define TRION_CAL_VAL 0x44U

#define GCC_CAMERA_AHB 0x26004U
#define GCC_CAMERA_HF_AXI 0x26010U
#define GCC_CAMERA_SF_AXI 0x26014U

#define GDSC_TITAN_TOP 0xc1bcU
#define GDSC_IFE3 0xf070U

#define PLL0_OFF 0x0000U  /* Lucid 5LPE: EVEN 600 / ODD 400 / MAIN 1200 MHz */
#define PLL2_OFF 0x2000U  /* Zonda: 960 MHz (MCLK3 source) */
#define PLL6_OFF 0x11000U /* Lucid 5LPE: EVEN 400 MHz (IFE3 core) */

#define RCG_CAMNOC_AXI 0xc170U
#define RCG_SLOW_AHB 0x7058U
#define RCG_CSI3PHYTIMER 0x6074U
#define RCG_IFE3_CSID 0xf0a8U
#define RCG_IFE3 0xf07cU
#define RCG_CPHY_RX 0xa064U /* csiphy3 core clock parent, 400 MHz */
#define RCG_MCLK3 0x5064U

/* CAMCC leaf branches: enable_reg == halt_reg. */
#define BR_CAMNOC_AXI 0xc18cU
#define BR_CPAS_AHB 0xc168U
#define BR_CSIPHY3 0x6090U
#define BR_CSI3PHYTIMER 0x608cU
#define BR_IFE3 0xf094U
#define BR_IFE3_AXI 0xf0d4U
#define BR_IFE3_CPHY_RX 0xf0d0U
#define BR_IFE3_CSID 0xf0c0U
#define BR_MCLK3 0x507cU

static uint32_t cc_rd(unsigned off) {
    return cam_rd(CAMCC_VA, off);
}
static void cc_wr(unsigned off, uint32_t v) {
    cam_wr(CAMCC_VA, off, v);
}
static void cc_set(unsigned off, uint32_t mask, uint32_t val) {
    cc_wr(off, (cc_rd(off) & ~mask) | (val & mask));
}

static int branch_is_on(uint32_t v) {
    if (!(v & BRANCH_OFF))
        return 1;
    return ((v >> BRANCH_FSM_SHIFT) & 7U) == BRANCH_FSM_ON;
}

static int branch_enable(unsigned reg) {
    cc_set(reg, BRANCH_EN, BRANCH_EN);
    for (unsigned i = 0; i < 1000; i++) {
        if (branch_is_on(cc_rd(reg)))
            return 0;
        cam_delay_us(10);
    }
    slog("camcc: branch 0x%x not on (0x%x)\n", reg, cc_rd(reg));
    return -1;
}

static int gdsc_power_on(unsigned gdscr) {
    /* GDSC wait vals 2/2/0xf; the 2/8/2 defaults break the CAMNOC power-up handshake. */
    cc_set(gdscr, 0xfff000U, (0x2U << 20) | (0x2U << 16) | (0xfU << 12));
    cc_set(gdscr, GDSC_SW_COLLAPSE, 0);
    cam_delay_us(10);
    for (unsigned i = 0; i < 1000; i++) {
        if (cc_rd(gdscr) & GDSC_PWR_ON)
            break;
        cam_delay_us(10);
    }
    if (!(cc_rd(gdscr) & GDSC_PWR_ON)) {
        slog("camcc: gdsc 0x%x did not power on (%x)\n", gdscr, cc_rd(gdscr));
        return -1;
    }
    cc_set(gdscr, GDSC_RETAIN_MEM | GDSC_RETAIN_PERIPH, GDSC_RETAIN_MEM | GDSC_RETAIN_PERIPH);
    cam_delay_us(10);
    cc_set(gdscr, GDSC_RETAIN_FF, GDSC_RETAIN_FF);
    return 0;
}

static int rcg_enable(unsigned cmd, uint32_t cfg, int has_mnd, uint32_t m, uint32_t n, uint32_t d) {
    cc_set(cmd, CMD_ROOT_EN, CMD_ROOT_EN);
    for (unsigned i = 0; i < 1000; i++) {
        if (!(cc_rd(cmd) & CMD_ROOT_OFF))
            break;
        cam_delay_us(10);
    }
    if (cc_rd(cmd) & CMD_ROOT_OFF) {
        slog("camcc: rcg 0x%x root stays off (%x)\n", cmd, cc_rd(cmd));
        return -1;
    }
    if (has_mnd) {
        cc_wr(cmd + RCG_M, m & 0xffU);
        cc_wr(cmd + RCG_N, n & 0xffU);
        cc_wr(cmd + RCG_D, d & 0xffU);
    }
    cc_wr(cmd + RCG_CFG, cfg);
    cc_set(cmd, CMD_UPDATE, CMD_UPDATE);
    for (unsigned i = 0; i < 10000; i++) {
        if (!(cc_rd(cmd) & CMD_UPDATE))
            return 0;
        cam_delay_us(10);
    }
    slog("camcc: rcg 0x%x update timeout cmd=%x cfg=%x (wrote %x)\n", cmd, cc_rd(cmd),
         cc_rd(cmd + RCG_CFG), cfg);
    return -1;
}

/* Lock detect is PLL_MODE bit31, not the STATUS register. */
static int pll_wait_lock(unsigned mode_off) {
    for (unsigned i = 0; i < 10000; i++) {
        if (cc_rd(mode_off) & PLL_LOCK_DET)
            return 0;
        cam_delay_us(10);
    }
    return -1;
}

static int pll_is_enabled(unsigned off, unsigned opmode_off) {
    return (cc_rd(opmode_off) & PLL_RUN) && (cc_rd(off) & PLL_OUTCTRL);
}

static int pll_lucid_enable(unsigned off, uint32_t l, uint32_t alpha, uint32_t user_ctl,
                            uint32_t config_ctl) {
    unsigned mode = off + 0x0, opmode = off + 0x38, status = off + 0x30;
    unsigned user = off + 0x0c;

    slog("camcc: lucid pll 0x%x init mode=%x user=%x opmode=%x status=%x\n", off, cc_rd(mode),
         cc_rd(user), cc_rd(opmode), cc_rd(status));
    if (pll_is_enabled(mode, opmode))
        return 0;
    /* Safe to rewrite the full config while the PLL is off. */
    cc_wr(off + 0x04, l);             /* L_VAL */
    cc_wr(off + 0x08, TRION_CAL_VAL); /* CAL_L_VAL */
    cc_wr(off + 0x40, alpha);         /* ALPHA_VAL */
    cc_wr(off + 0x18, config_ctl);    /* CONFIG_CTL */
    cc_wr(off + 0x1c, 0x00002261U);   /* CONFIG_CTL_U */
    cc_wr(off + 0x20, 0x2a9a699cU);   /* CONFIG_CTL_U1 */
    cc_wr(off + 0x24, 0x00000000U);   /* TEST_CTL */
    cc_wr(off + 0x28, 0x00000000U);   /* TEST_CTL_U */
    cc_wr(off + 0x2c, 0x01800000U);   /* TEST_CTL_U1 */
    cc_wr(off + 0x0c, user_ctl);      /* USER_CTL (postdivs) */
    cc_wr(off + 0x10, 0x00000805U);   /* USER_CTL_U */
    cc_wr(off + 0x14, 0x00000000U);   /* USER_CTL_U1 */

    if (cc_rd(user) & LUCID_ENABLE_VOTE_RUN) {
        cc_wr(opmode, PLL_RUN);
        return pll_wait_lock(mode);
    }
    cc_set(mode, PLL_OUTCTRL, 0);
    cc_wr(opmode, PLL_STANDBY);
    cc_set(mode, PLL_RESET_N, PLL_RESET_N);
    cam_delay_us(1);
    cc_wr(opmode, PLL_RUN);
    if (pll_wait_lock(mode) != 0) {
        slog("camcc: lucid pll 0x%x lock timeout mode=%x user=%x opmode=%x status=%x cfg=%x\n", off,
             cc_rd(mode), cc_rd(user), cc_rd(opmode), cc_rd(status), cc_rd(off + 0x18));
        return -1;
    }
    cc_set(user, LUCID_OUT_MASK, LUCID_OUT_MASK);
    cc_set(mode, PLL_OUTCTRL, PLL_OUTCTRL);
    return 0;
}

static int pll_zonda_enable(unsigned off, uint32_t l, uint32_t alpha) {
    unsigned mode = off + 0x0, opmode = off + 0x28, status = off + 0x38;
    unsigned user = off + 0x0c;

    if (pll_is_enabled(mode, opmode))
        return 0;
    cc_wr(off + 0x04, l);           /* L_VAL */
    cc_wr(off + 0x08, alpha);       /* ALPHA_VAL */
    cc_wr(off + 0x10, 0x08200800U); /* CONFIG_CTL */
    cc_wr(off + 0x14, 0x05028011U); /* CONFIG_CTL_U */
    cc_wr(off + 0x18, 0x08000000U); /* CONFIG_CTL_U1 */
    cc_wr(off + 0x0c, 0x00000000U); /* USER_CTL */
    cc_wr(off + 0x1c, 0x00000000U); /* TEST_CTL */
    cc_wr(off + 0x20, 0x00000000U); /* TEST_CTL_U */
    cc_wr(off + 0x24, 0x00000000U); /* TEST_CTL_U1 */

    if (cc_rd(mode) & PLL_VOTE_FSM_ENA) {
        cc_wr(opmode, PLL_RUN);
        return pll_wait_lock(mode);
    }
    cc_set(mode, PLL_BYPASSNL, PLL_BYPASSNL);
    cam_delay_us(1);
    cc_set(mode, PLL_RESET_N, PLL_RESET_N);
    cc_wr(opmode, PLL_RUN);
    if (pll_wait_lock(mode) != 0) {
        slog("camcc: zonda pll 0x%x lock timeout (status=%x)\n", off, cc_rd(status));
        return -1;
    }
    cc_set(user, ZONDA_OUT_MASK, ZONDA_OUT_MASK);
    cc_set(mode, PLL_OUTCTRL, PLL_OUTCTRL);
    return 0;
}

int camcc_init(void) {
    /* GCC camera AHB (CAMCC iface parent) + HF/SF AXI NoC branches. */
    cam_wr(GCC_VA, GCC_CAMERA_AHB, cam_rd(GCC_VA, GCC_CAMERA_AHB) | BRANCH_EN);
    cam_wr(GCC_VA, GCC_CAMERA_HF_AXI, cam_rd(GCC_VA, GCC_CAMERA_HF_AXI) | BRANCH_EN);
    cam_wr(GCC_VA, GCC_CAMERA_SF_AXI, cam_rd(GCC_VA, GCC_CAMERA_SF_AXI) | BRANCH_EN);
    cam_mb();
    cam_delay_us(10);

    /* GDSC handshake clock (0xc1e4) before the top power domain. */
    cc_set(0xc1e4U, BRANCH_EN, BRANCH_EN);
    cam_delay_us(10);
    if (gdsc_power_on(GDSC_TITAN_TOP) != 0)
        return -1;

    /* PLL0: csiphy timer/csid/camnoc; PLL6: IFE3 core; PLL2: mclk3. */
    if (pll_lucid_enable(PLL0_OFF, 0x3eU, 0x8000U, 0x00003100U, 0x20485699U) != 0)
        return -2;
    slog("camcc: pll0 mode=%x user=%x opmode=%x\n", cc_rd(PLL0_OFF), cc_rd(PLL0_OFF + 0x0c),
         cc_rd(PLL0_OFF + 0x38));
    if (pll_lucid_enable(PLL6_OFF, 0x29U, 0xaaaaU, 0x00000100U, 0x20486699U) != 0)
        return -3;
    slog("camcc: pll6 mode=%x user=%x opmode=%x\n", cc_rd(PLL6_OFF), cc_rd(PLL6_OFF + 0x0c),
         cc_rd(PLL6_OFF + 0x38));
    if (pll_zonda_enable(PLL2_OFF, 0x32U, 0x0U) != 0)
        return -4;
    slog("camcc: pll2 mode=%x user=%x opmode=%x\n", cc_rd(PLL2_OFF), cc_rd(PLL2_OFF + 0x0c),
         cc_rd(PLL2_OFF + 0x28));

    /* IFE3 GDSC must be up before its RCGs/branches: RCG 0xf07c lives inside it, else CMD_UPDATE
     * hangs. */
    if (gdsc_power_on(GDSC_IFE3) != 0)
        return -7;

    /* RCG CFG = (src << 8) | (2*div - 1). */
    if (rcg_enable(RCG_SLOW_AHB, (0U << 8) | 1U, 0, 0, 0, 0) != 0 ||
        rcg_enable(RCG_CAMNOC_AXI, (3U << 8) | 1U, 0, 0, 0, 0) != 0 ||
        rcg_enable(RCG_CSI3PHYTIMER, (2U << 8) | 3U, 0, 0, 0, 0) != 0 ||
        rcg_enable(RCG_CPHY_RX, (3U << 8) | 1U, 0, 0, 0, 0) != 0 ||
        rcg_enable(RCG_IFE3_CSID, (3U << 8) | 1U, 0, 0, 0, 0) != 0 ||
        rcg_enable(RCG_IFE3, (6U << 8) | 1U, 0, 0, 0, 0) != 0)
        return -5;
    if (rcg_enable(RCG_MCLK3, (5U << 8) | 19U | CFG_MODE_DUAL_EDGE, 1, 1U, 0xfcU, 0xfbU) != 0)
        return -6;

    if (branch_enable(BR_CPAS_AHB) != 0 || branch_enable(BR_CAMNOC_AXI) != 0 ||
        branch_enable(BR_CSIPHY3) != 0 || branch_enable(BR_CSI3PHYTIMER) != 0 ||
        branch_enable(BR_IFE3_CSID) != 0 || branch_enable(BR_IFE3_CPHY_RX) != 0 ||
        branch_enable(BR_IFE3) != 0 || branch_enable(BR_IFE3_AXI) != 0 ||
        branch_enable(BR_MCLK3) != 0)
        return -8;

    cam_mb();
    slog("camcc: clocks up (csiphy3 timer 300M, csid3/ife3 400M, mclk3 24M)\n");
    return 0;
}