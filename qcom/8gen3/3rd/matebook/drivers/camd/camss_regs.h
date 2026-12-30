/* SPDX-License-Identifier: GPL-2.0-only */
/* SC8280XP CAMSS offsets: CSIPHY3 (3ph 1.0 gen2), CSID3 gen2, VFE 17x; from mainline camss. */
#ifndef GAOKUN_CAMERA_CAMSS_REGS_H
#define GAOKUN_CAMERA_CAMSS_REGS_H

#include <stdint.h>

#define CSIPHY_CMN_CTRL(n) (0x800U + 0x4U * (n))
#define CSIPHY_CMN_CLK_ENABLE (1U << 7)
#define CSIPHY_CMN_PWRDN_B (1U << 0)

/* CSIPHY lane parameter types. */
#define CSIPHY_PARAM_DEFAULT 0U
#define CSIPHY_PARAM_SETTLE 2U /* replace data with settle count lower byte */
#define CSIPHY_PARAM_DNP 4U    /* do not program */

typedef struct csiphy_lane_reg {
    uint16_t addr;
    uint8_t data;
    uint8_t type;
} csiphy_lane_reg_s;

/* lane_regs_sc8280xp[]: 4 data lanes (0,1,2,3) + clock lane 7. */
static const csiphy_lane_reg_s csiphy3_lane_regs[] = {
    {0x0004, 0x0C, 0}, {0x002C, 0x01, 0}, {0x0034, 0x0F, 0}, {0x001C, 0x0A, 0}, {0x0014, 0x60, 0},
    {0x0028, 0x00, 4}, {0x003C, 0xB8, 0}, {0x0000, 0x90, 0}, {0x0008, 0x0E, 2}, {0x000C, 0x00, 4},
    {0x0010, 0x52, 0}, {0x0038, 0xFE, 0}, {0x0060, 0x00, 0}, {0x0064, 0x7F, 0}, {0x0704, 0x0C, 0},
    {0x072C, 0x01, 0}, {0x0734, 0x0F, 0}, {0x071C, 0x0A, 0}, {0x0714, 0x60, 0}, {0x0728, 0x04, 0},
    {0x073C, 0xB8, 0}, {0x0700, 0x80, 0}, {0x0708, 0x0E, 2}, {0x070C, 0xA5, 0}, {0x0710, 0x52, 0},
    {0x0738, 0x1F, 0}, {0x0760, 0x00, 0}, {0x0764, 0x7F, 0}, {0x0204, 0x0C, 0}, {0x022C, 0x01, 0},
    {0x0234, 0x0F, 0}, {0x021C, 0x0A, 0}, {0x0214, 0x60, 0}, {0x0228, 0x00, 4}, {0x023C, 0xB8, 0},
    {0x0200, 0x90, 0}, {0x0208, 0x0E, 2}, {0x020C, 0x00, 4}, {0x0210, 0x52, 0}, {0x0238, 0xFE, 0},
    {0x0260, 0x00, 0}, {0x0264, 0x7F, 0}, {0x0404, 0x0C, 0}, {0x042C, 0x01, 0}, {0x0434, 0x0F, 0},
    {0x041C, 0x0A, 0}, {0x0414, 0x60, 0}, {0x0428, 0x00, 4}, {0x043C, 0xB8, 0}, {0x0400, 0x90, 0},
    {0x0408, 0x0E, 2}, {0x040C, 0x00, 4}, {0x0410, 0x52, 0}, {0x0438, 0xFE, 0}, {0x0460, 0x00, 0},
    {0x0464, 0x7F, 0}, {0x0604, 0x0C, 0}, {0x062C, 0x01, 0}, {0x0634, 0x0F, 0}, {0x061C, 0x0A, 0},
    {0x0614, 0x60, 0}, {0x0628, 0x00, 4}, {0x063C, 0xB8, 0}, {0x0600, 0x90, 0}, {0x0608, 0x0E, 2},
    {0x060C, 0x00, 4}, {0x0610, 0x52, 0}, {0x0638, 0xFE, 0}, {0x0660, 0x00, 0}, {0x0664, 0x7F, 0},
};
#define CSIPHY3_LANE_REGS_COUNT (sizeof(csiphy3_lane_regs) / sizeof(csiphy3_lane_regs[0]))

/* CSID gen2 (non-lite). */
#define CSID_RST_STROBES 0x10U
#define CSID_RX_IRQ_STATUS 0x20U
#define CSID_RX_IRQ_MASK 0x24U
#define CSID_RX_IRQ_CLEAR 0x28U
#define CSID_RDI_IRQ_STATUS(n) (0x40U + 0x10U * (n))
#define CSID_RDI_IRQ_MASK(n) (0x44U + 0x10U * (n))
#define CSID_RDI_IRQ_CLEAR(n) (0x48U + 0x10U * (n))
#define CSID_TOP_IRQ_STATUS 0x70U
#define CSID_TOP_IRQ_MASK 0x74U
#define CSID_TOP_IRQ_CLEAR 0x78U
#define CSID_IRQ_CMD 0x80U
#define CSID_RX_CFG0 0x100U
#define CSID_RX_CFG1 0x104U
#define CSID_RDI_CFG0(n) (0x300U + 0x100U * (n))
#define CSID_RDI_CFG1(n) (0x304U + 0x100U * (n))
#define CSID_RDI_CTRL(n) (0x308U + 0x100U * (n))
#define CSID_RDI_FRM_DROP_PATTERN(n) (0x30CU + 0x100U * (n))
#define CSID_RDI_FRM_DROP_PERIOD(n) (0x310U + 0x100U * (n))
#define CSID_RDI_IRQ_SUBSAMPLE_PATTERN(n) (0x314U + 0x100U * (n))
#define CSID_RDI_IRQ_SUBSAMPLE_PERIOD(n) (0x318U + 0x100U * (n))
#define CSID_RDI_RPP_PIX_DROP_PATTERN(n) (0x324U + 0x100U * (n))
#define CSID_RDI_RPP_PIX_DROP_PERIOD(n) (0x328U + 0x100U * (n))
#define CSID_RDI_RPP_LINE_DROP_PATTERN(n) (0x32CU + 0x100U * (n))
#define CSID_RDI_RPP_LINE_DROP_PERIOD(n) (0x330U + 0x100U * (n))

#define CSID_DECODE_PAYLOAD_ONLY 0xfU
#define CSID_DECODE_UNCOMPRESSED_10 0x2U /* unpack RAW10 to 16-bit plain */
#define CSID_DT_RAW10 0x2bU

/* VFE 17x. */
#define VFE_GLOBAL_RESET_CMD 0x018U
#define VFE_IRQ_CMD 0x058U
#define VFE_IRQ_MASK_0 0x05cU
#define VFE_IRQ_MASK_1 0x060U
#define VFE_IRQ_CLEAR_0 0x064U
#define VFE_IRQ_CLEAR_1 0x068U
#define VFE_IRQ_STATUS_0 0x06cU
#define VFE_IRQ_STATUS_1 0x070U
#define VFE_VIOLATION_STATUS 0x07cU
#define VFE_REG_UPDATE_CMD 0x4acU
#define VFE_BUS_IRQ_MASK(n) (0x2044U + 0x4U * (n))
#define VFE_BUS_IRQ_CLEAR(n) (0x2050U + 0x4U * (n))
#define VFE_BUS_IRQ_STATUS(n) (0x205cU + 0x4U * (n))
#define VFE_BUS_IRQ_CLEAR_GLOBAL 0x2068U
#define VFE_BUS_WM_DEBUG_STATUS_CFG 0x226cU
#define VFE_BUS_WM_ADDR_SYNC_FRAME_HEADER 0x2080U
#define VFE_BUS_WM_ADDR_SYNC_NO_SYNC 0x2084U
#define VFE_BUS_WM_CGC_OVERRIDE 0x200cU
#define VFE_BUS_WM_TEST_BUS_CTRL 0x211cU
#define VFE_BUS_WM_CFG(n) (0x2208U + 0x100U * (n))
#define VFE_BUS_WM_IMAGE_ADDR(n) (0x2214U + 0x100U * (n))
#define VFE_BUS_WM_BUFFER_WIDTH_CFG(n) (0x221cU + 0x100U * (n))
#define VFE_BUS_WM_BUFFER_HEIGHT_CFG(n) (0x2220U + 0x100U * (n))
#define VFE_BUS_WM_PACKER_CFG(n) (0x2224U + 0x100U * (n))
#define VFE_BUS_WM_STRIDE(n) (0x2228U + 0x100U * (n))
#define VFE_BUS_WM_FRAME_INC(n) (0x2258U + 0x100U * (n))
#define VFE_BUS_WM_BURST_LIMIT(n) (0x225cU + 0x100U * (n))

#define VFE_RESET_ACK (1U << 31)
#define VFE_RDI_REG_UPDATE(n) (1U << ((n) + 5))
#define VFE_WM_CFG_EN (1U << 0)
#define VFE_WM_CFG_MODE_MIPI_RAW (1U << 1)
#define VFE_BUS_WM_BUF_DONE(n) (1U << (n))
#define VFE_REG_UPDATE_RDI(n) (1U << ((n) + 1))

#endif /* GAOKUN_CAMERA_CAMSS_REGS_H */