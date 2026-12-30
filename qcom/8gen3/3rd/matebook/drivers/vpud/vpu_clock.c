/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal videocc path for the SC8280XP Iris VPU. Mirrors what the Linux
 * videocc-sm8350 and iris power code program for the same three clocks:
 * gcc_video_axi0_clk, video_cc_mvs0c_clk and video_cc_mvs0_clk.
 */
#include "vpu_clock.h"
#include "vpu_hw.h"

#include "vpu_os.h"

/* GCC video AXI0 branch and its ARES bit (gcc-sc8280xp.c). */
#define GCC_VIDEO_AXI0_CLK_REG    0x0028010U
#define GCC_VIDEO_AXI0_CLK_ARES   (1U << 2)

/* videocc-sm8350.c sc8280xp data. */
#define VIDEO_CC_MVS0_CLK_SRC_RCGR 0x0b94U
#define VIDEO_CC_MVS0C_CLK_REG     0x0c34U
#define VIDEO_CC_MVS0_CLK_REG      0x0d34U
#define VIDEO_CC_MVS0C_CLK_ARES    (1U << 2)
#define VIDEO_CC_MVS0C_GDSC        0x0bf8U
#define VIDEO_CC_MVS0_GDSC         0x0d18U
#define VIDEO_PLL0_OFFSET          0x042cU

#define RCG_CMD        0x0U
#define RCG_CFG        0x4U
#define RCG_M          0x8U
#define RCG_N          0xcU
#define RCG_D          0x10U
#define CMD_UPDATE     (1U << 0)
#define CMD_ROOT_EN    (1U << 1)
#define CMD_ROOT_OFF   (1U << 31)
#define CFG_SRC_SEL_SHIFT 8
#define CFG_MODE_DUAL_EDGE (0x2U << 12)

#define GDSC_SW_COLLAPSE   (1U << 0)
#define GDSC_HW_CONTROL    (1U << 1)
#define GDSC_SW_OVERRIDE   (1U << 2)
#define GDSC_RETAIN_FF     (1U << 11)
#define GDSC_RETAIN_PERIPH (1U << 13)
#define GDSC_RETAIN_MEM    (1U << 14)
#define GDSC_PWR_ON        (1U << 31)
#define GDSC_WAITS         ((0x2U << 20) | (0x8U << 16) | (0x2U << 12))
#define GDSC_WAIT_MASK     ((0xfU << 20) | (0xfU << 16) | (0xfU << 12))

#define PLL_MODE_OFF      0x00U
#define PLL_LVAL_OFF      0x04U
#define PLL_CAL_LVAL_OFF  0x08U
#define PLL_USER_OFF      0x0cU
#define PLL_USER_U_OFF    0x10U
#define PLL_USER_U1_OFF   0x14U
#define PLL_CONFIG_OFF    0x18U
#define PLL_CONFIG_U_OFF  0x1cU
#define PLL_CONFIG_U1_OFF 0x20U
#define PLL_TEST_OFF      0x24U
#define PLL_TEST_U_OFF    0x28U
#define PLL_TEST_U1_OFF   0x2cU
#define PLL_OPMODE_OFF    0x38U
#define PLL_ALPHA_OFF     0x40U

#define PLL_OUTCTRL       (1U << 0)
#define PLL_RESET_N       (1U << 2)
#define PLL_LOCK_DET      (1U << 31)
#define PLL_RUN           0x1U
#define PLL_STANDBY       0x0U
#define PLL_OUT_MASK      0x7U
#define LUCID_5LPE_ENABLE_VOTE_RUN (1U << 21)

static int branch_enable(uint32_t reg)
{
	uint32_t v;
	unsigned i;

	v = vpu_cc_rd(reg);
	v |= 1U;
	vpu_cc_wr(reg, v);
	for (i = 0; i < 10000; i++) {
		if (!(vpu_cc_rd(reg) & GDSC_PWR_ON))
			return 0;
		vpu_delay_us(1);
	}
	log_error("vpu: video clock 0x%x stuck off (%x)\n", reg, vpu_cc_rd(reg));
	return -1;
}

static int gdsc_power_on(uint32_t gdscr)
{
	unsigned i;
	uint32_t v;

	/* Match gdsc_init(): SW collapse/override off, HW control off, wait
	 * values 2/8/2; then release SW collapse and wait for PWR_ON. */
	v = vpu_cc_rd(gdscr);
	v &= ~(GDSC_HW_CONTROL | GDSC_SW_OVERRIDE | GDSC_WAIT_MASK);
	v |= GDSC_WAITS;
	vpu_cc_wr(gdscr, v);
	v &= ~GDSC_SW_COLLAPSE;
	vpu_cc_wr(gdscr, v);
	for (i = 0; i < 2000; i++) {
		if (vpu_cc_rd(gdscr) & GDSC_PWR_ON)
			break;
		vpu_delay_us(1);
	}
	if (!(vpu_cc_rd(gdscr) & GDSC_PWR_ON)) {
		log_error("vpu: GDSC 0x%x power-on timeout (%x)\n",
			  gdscr, vpu_cc_rd(gdscr));
		return -1;
	}
	vpu_cc_wr(gdscr, vpu_cc_rd(gdscr) | GDSC_RETAIN_MEM |
			  GDSC_RETAIN_PERIPH);
	vpu_delay_us(1);
	vpu_cc_wr(gdscr, vpu_cc_rd(gdscr) | GDSC_RETAIN_FF);
	return 0;
}

static void toggle_reset(uint32_t reg, uint32_t bit)
{
	vpu_cc_wr(reg, vpu_cc_rd(reg) | bit);
	vpu_delay_us(400);
	vpu_cc_wr(reg, vpu_cc_rd(reg) & ~bit);
	vpu_delay_us(10);
}

/* GCC_VIDEO_AXI0_CLK_ARES lives in the GCC block, not videocc. */
static void toggle_reset_gcc(uint32_t reg, uint32_t bit)
{
	vpu_gcc_wr(reg, vpu_gcc_rd(reg) | bit);
	vpu_delay_us(400);
	vpu_gcc_wr(reg, vpu_gcc_rd(reg) & ~bit);
	vpu_delay_us(10);
}

static int rcg_config(uint32_t cmd, uint32_t cfg)
{
	unsigned i;

	vpu_cc_wr(cmd + RCG_CMD, vpu_cc_rd(cmd + RCG_CMD) | CMD_ROOT_EN);
	for (i = 0; i < 1000; i++) {
		if (!(vpu_cc_rd(cmd + RCG_CMD) & CMD_ROOT_OFF))
			break;
		vpu_delay_us(10);
	}
	if (vpu_cc_rd(cmd + RCG_CMD) & CMD_ROOT_OFF) {
		log_error("vpu: RCG 0x%x root stays off\n", cmd);
		return -1;
	}
	vpu_cc_wr(cmd + RCG_CFG, cfg);
	vpu_cc_wr(cmd + RCG_CMD, vpu_cc_rd(cmd + RCG_CMD) | CMD_UPDATE);
	for (i = 0; i < 10000; i++) {
		if (!(vpu_cc_rd(cmd + RCG_CMD) & CMD_UPDATE))
			return 0;
		vpu_delay_us(10);
	}
	log_error("vpu: RCG 0x%x update timeout (cmd=%x cfg=%x)\n",
		  cmd, vpu_cc_rd(cmd + RCG_CMD), vpu_cc_rd(cmd + RCG_CFG));
	return -1;
}

static int pll0_enable(void)
{
	const uint32_t off = VIDEO_PLL0_OFFSET;
	unsigned i;

	/* A live PLL is configured by whoever enabled it; do not tear it down. */
	if ((vpu_cc_rd(off + PLL_MODE_OFF) & PLL_OUTCTRL) &&
	    (vpu_cc_rd(off + PLL_OPMODE_OFF) & PLL_RUN))
		return 0;

	/* video_pll0_config: L=0x25, alpha=0x8000 -> 720 MHz from 19.2 MHz. */
	vpu_cc_wr(off + PLL_LVAL_OFF, 0x25U);
	vpu_cc_wr(off + PLL_CAL_LVAL_OFF, 0x44U);
	vpu_cc_wr(off + PLL_ALPHA_OFF, 0x8000U);
	vpu_cc_wr(off + PLL_CONFIG_OFF, 0x20485699U);
	vpu_cc_wr(off + PLL_CONFIG_U_OFF, 0x00002261U);
	vpu_cc_wr(off + PLL_CONFIG_U1_OFF, 0x2a9a699cU);
	vpu_cc_wr(off + PLL_USER_OFF, 0U);
	vpu_cc_wr(off + PLL_USER_U_OFF, 0x00000805U);
	vpu_cc_wr(off + PLL_USER_U1_OFF, 0U);
	vpu_cc_wr(off + PLL_TEST_OFF, 0U);
	vpu_cc_wr(off + PLL_TEST_U_OFF, 0U);
	vpu_cc_wr(off + PLL_TEST_U1_OFF, 0x01800000U);

	/* Disable the outputs, put the PLL in standby, then release reset. */
	vpu_cc_wr(off + PLL_MODE_OFF, vpu_cc_rd(off + PLL_MODE_OFF) & ~PLL_OUTCTRL);
	vpu_cc_wr(off + PLL_OPMODE_OFF, PLL_STANDBY);
	vpu_cc_wr(off + PLL_MODE_OFF, vpu_cc_rd(off + PLL_MODE_OFF) | PLL_RESET_N);
	if (vpu_cc_rd(off + PLL_USER_OFF) & LUCID_5LPE_ENABLE_VOTE_RUN) {
		log_warn("vpu: video PLL0 is in HFI vote mode\n");
		return 0;
	}
	vpu_cc_wr(off + PLL_OPMODE_OFF, PLL_RUN);
	for (i = 0; i < 10000; i++) {
		if (vpu_cc_rd(off + PLL_MODE_OFF) & PLL_LOCK_DET)
			break;
		vpu_delay_us(10);
	}
	if (!(vpu_cc_rd(off + PLL_MODE_OFF) & PLL_LOCK_DET)) {
		log_error("vpu: video PLL0 lock timeout (mode=%x op=%x)\n",
			  vpu_cc_rd(off + PLL_MODE_OFF),
			  vpu_cc_rd(off + PLL_OPMODE_OFF));
		return -1;
	}
	vpu_cc_wr(off + PLL_USER_OFF,
		  vpu_cc_rd(off + PLL_USER_OFF) | PLL_OUT_MASK);
	vpu_cc_wr(off + PLL_MODE_OFF, vpu_cc_rd(off + PLL_MODE_OFF) | PLL_OUTCTRL);
	return 0;
}

int vpu_clock_init(void)
{
	uint32_t g = vpu_gcc_rd(GCC_VIDEO_AXI0_CLK_REG);

	/* Enable the interface clock first; without it any VIDEOCC access can
	 * hang the bus (Linux prepares the iface clock before the core ones). */
	vpu_gcc_wr(GCC_VIDEO_AXI0_CLK_REG, g | 1U);
	vpu_delay_us(100);

	/* gcc_sc8280xp_critical_cbcrs: VIDEO_AHB 0x28004 and VIDEO_XO 0x28028
	 * are set by Linux's GCC probe before any video block is touched. */
	vpu_gcc_wr(0x28004U, vpu_gcc_rd(0x28004U) | 1U);
	vpu_delay_us(10);
	vpu_gcc_wr(0x28028U, vpu_gcc_rd(0x28028U) | 1U);
	vpu_delay_us(100);

	/* sc8280xp videocc critical_cbcrs: VIDEO_CC_AHB_CLK 0xe58 and
	 * VIDEO_CC_XO_CLK 0xf34.  Linux sets CBCR enable bit 0 for these in
	 * qcom_cc_clk_regs_configure() before touching any other videocc regs. */
	vpu_cc_wr(0x0e58U, 1U);
	vpu_cc_wr(0x0f34U, 1U);
	vpu_delay_us(100);

	if (gdsc_power_on(VIDEO_CC_MVS0C_GDSC) != 0)
		return -1;

	/* bus reset (GCC) and controller core reset (videocc reset #2). */
	toggle_reset_gcc(GCC_VIDEO_AXI0_CLK_REG, GCC_VIDEO_AXI0_CLK_ARES);
	toggle_reset(VIDEO_CC_MVS0C_CLK_REG, VIDEO_CC_MVS0C_CLK_ARES);

	if (pll0_enable() != 0)
		return -2;
	/* PLL0 main output, divider 1: 720 MHz from the 8280xp table. */
	if (rcg_config(VIDEO_CC_MVS0_CLK_SRC_RCGR, (1U << CFG_SRC_SEL_SHIFT) | 1U) != 0)
		return -3;
	if (branch_enable(VIDEO_CC_MVS0C_CLK_REG) != 0)
		return -4;
	if (gdsc_power_on(VIDEO_CC_MVS0_GDSC) != 0)
		return -5;
	if (branch_enable(VIDEO_CC_MVS0_CLK_REG) != 0)
		return -6;

	log_info("vpu: clocks on (mvs0c=%x mvs0=%x)\n",
		 vpu_cc_rd(VIDEO_CC_MVS0C_CLK_REG),
		 vpu_cc_rd(VIDEO_CC_MVS0_CLK_REG));
	return 0;
}

void vpu_clock_switch_to_hwmode(void)
{
	uint32_t v = vpu_cc_rd(VIDEO_CC_MVS0_GDSC);

	vpu_cc_wr(VIDEO_CC_MVS0_GDSC, v | GDSC_HW_CONTROL);
	vpu_delay_us(1);
}
