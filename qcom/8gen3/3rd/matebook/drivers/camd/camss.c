/* SPDX-License-Identifier: GPL-2.0-only */
#include "camss.h"
#include "camss_regs.h"
#include "cam_hw.h"
#include "cam_smmu.h"
#include "hi846.h"
#include <ewoksys/klog.h>
#include <unistd.h>

static void phy_wr(unsigned off, uint32_t v) {
    cam_wr(CSIPHY3_VA, off, v);
}
static uint32_t csid_rd(unsigned off) {
    return cam_rd(CSID3_VA, off);
}
static void csid_wr(unsigned off, uint32_t v) {
    cam_wr(CSID3_VA, off, v);
}
static uint32_t vfe_rd(unsigned off) {
    return cam_rd(VFE3_VA, off);
}
static void vfe_wr(unsigned off, uint32_t v) {
    cam_wr(VFE3_VA, off, v);
}

static uint8_t settle_cnt_calc(uint32_t link_freq, uint32_t timer_clk) {
    if (link_freq == 0)
        return 0;
    uint64_t ui = 1000000000000ULL / link_freq / 2ULL;    /* ps */
    uint64_t t_hs_settle = 85000ULL + 6ULL * ui;          /* ps */
    uint64_t timer_period = 1000000000000ULL / timer_clk; /* ps */
    uint64_t cnt = t_hs_settle / timer_period;

    return cnt > 6 ? (uint8_t)(cnt - 6) : 0;
}

int camss_csiphy3_init(uint32_t link_freq) {
    /* CSI3PHYTIMER runs at 300 MHz (camcc). */
    uint8_t settle = settle_cnt_calc(link_freq, 300000000U);

    phy_wr(CSIPHY_CMN_CTRL(5),
           CSIPHY_CMN_CLK_ENABLE | (1U << 0) | (1U << 2) | (1U << 4) | (1U << 6));
    phy_wr(CSIPHY_CMN_CTRL(6), CSIPHY_CMN_PWRDN_B);
    phy_wr(CSIPHY_CMN_CTRL(7), 0x02U);
    phy_wr(CSIPHY_CMN_CTRL(0), 0x00U);

    for (unsigned i = 0; i < CSIPHY3_LANE_REGS_COUNT; i++) {
        const csiphy_lane_reg_s* r = &csiphy3_lane_regs[i];
        uint32_t val;

        if (r->type == CSIPHY_PARAM_DNP)
            continue;
        val = r->type == CSIPHY_PARAM_SETTLE ? settle : r->data;
        phy_wr(r->addr, val);
    }
    /* IRQs off: frame-end is polled on the VFE. */
    for (unsigned i = 11; i < 22; i++)
        phy_wr(CSIPHY_CMN_CTRL(i), 0);
    cam_mb();
    slog("camss: csiphy3 up, settle=%u link=%uHz\n", settle, link_freq);
    return 0;
}

int camss_csid3_init(void) {
    csid_wr(CSID_TOP_IRQ_CLEAR, 1);
    csid_wr(CSID_IRQ_CMD, 1);
    csid_wr(CSID_TOP_IRQ_MASK, 1);
    csid_wr(CSID_IRQ_CMD, 1);
    csid_wr(CSID_RST_STROBES, 0x1eU);
    int ok = 0;
    for (unsigned i = 0; i < 1000; i++) {
        if (csid_rd(CSID_TOP_IRQ_STATUS) & 1U) {
            ok = 1;
            break;
        }
        cam_delay_us(10);
    }
    csid_wr(CSID_TOP_IRQ_CLEAR, 1);
    csid_wr(CSID_IRQ_CMD, 1U << 0);
    if (!ok) {
        slog("camss: csid3 reset timeout\n");
        return -1;
    }

    csid_wr(CSID_RX_CFG0, (4U - 1U) | (0x3210U << 4) | (3U << 20));
    csid_wr(CSID_RX_CFG1, (1U << 0) | (1U << 6));

    /* RDI0: packed RAW10 payload (4 pixels / 5 bytes), VC0. */
    csid_wr(CSID_RDI_CFG0(0), (1U << 0) | (1U << 1) | (1U << 2) | (CSID_DECODE_PAYLOAD_ONLY << 12) |
                                  (CSID_DT_RAW10 << 16));
    csid_wr(CSID_RDI_CFG1(0), 2U);
    csid_wr(CSID_RDI_FRM_DROP_PERIOD(0), 1);
    csid_wr(CSID_RDI_FRM_DROP_PATTERN(0), 0);
    csid_wr(CSID_RDI_IRQ_SUBSAMPLE_PERIOD(0), 1);
    csid_wr(CSID_RDI_IRQ_SUBSAMPLE_PATTERN(0), 0);
    csid_wr(CSID_RDI_RPP_PIX_DROP_PERIOD(0), 1);
    csid_wr(CSID_RDI_RPP_PIX_DROP_PATTERN(0), 0);
    csid_wr(CSID_RDI_RPP_LINE_DROP_PERIOD(0), 1);
    csid_wr(CSID_RDI_RPP_LINE_DROP_PATTERN(0), 0);
    csid_wr(CSID_RDI_CTRL(0), 0);
    cam_mb();
    return 0;
}

void camss_csid3_rdi_enable(void) {
    csid_wr(CSID_RDI_CFG0(0), csid_rd(CSID_RDI_CFG0(0)) | (1U << 31));
    csid_wr(CSID_RDI_CTRL(0), 1U);
    cam_mb();
}

int camss_vfe3_init(void) {
    vfe_wr(VFE_IRQ_MASK_0, VFE_RESET_ACK);
    cam_mb();
    vfe_wr(VFE_GLOBAL_RESET_CMD, 0x3fffU);
    int ok = 0;
    for (unsigned i = 0; i < 1000; i++) {
        if (vfe_rd(VFE_IRQ_STATUS_0) & VFE_RESET_ACK) {
            ok = 1;
            break;
        }
        cam_delay_us(10);
    }
    vfe_wr(VFE_IRQ_CLEAR_0, vfe_rd(VFE_IRQ_STATUS_0));
    vfe_wr(VFE_IRQ_CMD, 1U);
    if (!ok) {
        slog("camss: vfe3 reset timeout\n");
        return -1;
    }

    /* Unmask IRQs so status bits latch; completion is polled. */
    vfe_wr(VFE_IRQ_MASK_0, ~0U);
    vfe_wr(VFE_IRQ_MASK_1, ~0U);
    vfe_wr(VFE_BUS_IRQ_MASK(0), ~0U);
    vfe_wr(VFE_BUS_IRQ_MASK(1), ~0U);
    vfe_wr(VFE_BUS_IRQ_MASK(2), ~0U);

    vfe_wr(VFE_BUS_WM_DEBUG_STATUS_CFG, (1U << 1) | (1U << 7));
    vfe_wr(VFE_BUS_WM_ADDR_SYNC_FRAME_HEADER, 0);
    vfe_wr(VFE_BUS_WM_CGC_OVERRIDE, 0xFFFFFU);
    vfe_wr(VFE_BUS_WM_TEST_BUS_CTRL, 0);
    vfe_wr(VFE_BUS_WM_ADDR_SYNC_NO_SYNC, 0xFFFFFFU);
    vfe_wr(VFE_BUS_WM_BURST_LIMIT(0), 0xfU);
    vfe_wr(VFE_BUS_WM_BUFFER_WIDTH_CFG(0), 0xFF01U);
    vfe_wr(VFE_BUS_WM_BUFFER_HEIGHT_CFG(0), 0);
    vfe_wr(VFE_BUS_WM_PACKER_CFG(0), 0);
    vfe_wr(VFE_BUS_WM_STRIDE(0), 0xFF01U);
    vfe_wr(VFE_BUS_WM_CFG(0), VFE_WM_CFG_EN | VFE_WM_CFG_MODE_MIPI_RAW);
    cam_mb();
    return 0;
}

void camss_vfe3_arm(uint64_t iova, uint32_t stride, uint32_t height) {
    vfe_wr(VFE_BUS_WM_IMAGE_ADDR(0), (uint32_t)iova);
    vfe_wr(VFE_BUS_WM_FRAME_INC(0), stride * height);
    cam_mb();
    vfe_wr(VFE_REG_UPDATE_CMD, VFE_REG_UPDATE_RDI(0));
    cam_mb();
}

/* One-shot datapath dump on first frame timeout. */
static void camss_dump_status(void) {
    hi846_dump_stream();
    slog("camss: CSID rx_irq=%x cfg0=%x rdi_cfg0=%x rdi_ctrl=%x top_irq=%x rdi_irq=%x\n",
         csid_rd(CSID_RX_IRQ_STATUS), csid_rd(CSID_RX_CFG0), csid_rd(CSID_RDI_CFG0(0)),
         csid_rd(CSID_RDI_CTRL(0)), csid_rd(CSID_TOP_IRQ_STATUS), csid_rd(CSID_RDI_IRQ_STATUS(0)));
    slog("camss: VFE irq0=%x irq1=%x bus0=%x bus1=%x viol=%x wm_cfg=%x wm_st0=%x regupd=%x "
         "img_addr=%x\n",
         vfe_rd(VFE_IRQ_STATUS_0), vfe_rd(VFE_IRQ_STATUS_1), vfe_rd(VFE_BUS_IRQ_STATUS(0)),
         vfe_rd(VFE_BUS_IRQ_STATUS(1)), vfe_rd(VFE_VIOLATION_STATUS), vfe_rd(VFE_BUS_WM_CFG(0)),
         vfe_rd(0x2200U), vfe_rd(VFE_REG_UPDATE_CMD), vfe_rd(VFE_BUS_WM_IMAGE_ADDR(0)));
    cam_smmu_dump_fault();
    cam_smmu_scan_faults();
}

int camss_vfe3_wait_frame(uint32_t timeout_ms) {
    static int dumped;
    uint64_t deadline = cam_time_us() + (uint64_t)timeout_ms * 1000ULL;

    for (;;) {
        uint32_t bus1 = vfe_rd(VFE_BUS_IRQ_STATUS(1));
        if (bus1 & VFE_BUS_WM_BUF_DONE(0)) {
            vfe_wr(VFE_BUS_IRQ_CLEAR(1), bus1);
            vfe_wr(VFE_BUS_IRQ_CLEAR_GLOBAL, 1);
            vfe_wr(VFE_IRQ_CLEAR_0, vfe_rd(VFE_IRQ_STATUS_0));
            vfe_wr(VFE_IRQ_CLEAR_1, vfe_rd(VFE_IRQ_STATUS_1));
            vfe_wr(VFE_IRQ_CMD, 1U);
            cam_mb();
            return 1;
        }
        if (cam_time_us() >= deadline) {
            if (!dumped) {
                dumped = 1;
                camss_dump_status();
            }
            return 0;
        }
        cam_delay_us(200);
    }
}