/*
 * RTL8822CE bring-up on the Jetson Orin Nano M.2 Key-E slot (PCIe C1).
 *
 * Stages implemented here: attach the endpoint, map its register window,
 * provide the 8/16/32-bit accessors plus the DBI/MDIO indirect busses, run the
 * 8822C MAC power sequence, read the EFUSE for the permanent MAC and board
 * options, and download the firmware image the chip needs in order to run.
 * The HDMA TX/RX rings, scan and the 802.11 data path are the next stages.
 *
 * Everything here mirrors the upstream rtw88 driver
 * (drivers/net/wireless/realtek/rtw88: pci.c, mac.c, efuse.c, tx.c,
 * rtw8822c.c) for the RTL8822C/PCIe variant, adapted to a polled user-space
 * driver:
 * no interrupts, no msleep-style delays (the kernel timer tick is 1024Hz,
 * so short waits use the arch counter), and cache maintenance is not needed
 * because the register window is device memory.
 *
 * Whoever comes first cold-owns the controller; a later process inherits the
 * trained link (see bsp_pcie_inherit), so the probe and the daemon can run one
 * after the other without re-powering the slot.  Registers are accessed as
 * aligned Device memory: -mstrict-align plus the guard in the 16/32-bit
 * accessors below, because an unaligned or hole access on this platform
 * takes a synchronous external abort rather than returning garbage.
 */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <bsp/bsp_wifi.h>
#include <bsp/bsp_pcie.h>
#include <ewoksys/dma.h>
#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <orin_net.h>

/* ------------------------------------------------------------------ */
/*  8822C registers / bits (rtw88 reg.h + rtw8822c.h)                  */
/* ------------------------------------------------------------------ */

#define R_SYS_FUNC_EN      0x0002
#define  B_FEN_BB_GLB_RST  (1u << 1)
#define  B_FEN_BB_RSTB     (1u << 0)
/* Written to SYS_FUNC_EN+1 as-is: bit 2 of that byte is the CPU enable
 * (rtw88 passes BIT_FEN_CPUEN to the +1 offset without shifting it). */
#define  B_FEN_CPUEN       (1u << 2)
#define R_SYS_PW_CTRL      0x0004
#define  B_PFM_WOWL        (1u << 3)
#define R_SYS_CLK_CTRL     0x0008
#define  B_CPU_CLK_EN      (1u << 14)
#define R_RSV_CTRL         0x001C
#define  B_WLMCU_IOIF      (1u << 0)
#define R_RF_CTRL          0x001F
#define  B_RF_SDM_RSTB     (1u << 2)
#define  B_RF_RSTB         (1u << 1)
#define  B_RF_EN           (1u << 0)
#define R_ANAPARLDO_POW    0x0029
#define  B_LDOE25_PON      (1u << 0)
#define R_EFUSE_CTRL       0x0030
#define  B_EF_FLAG         (1u << 31)
#define  M_EF_ADDR         0x3ffu
#define  S_EF_ADDR         8
#define  M_EF_DATA         0xffu
#define R_LDO_EFUSE_CTRL   0x0034
#define  M_EFUSE_BANK_SEL  (3u << 8)
#define R_GPIO_MUXCFG      0x0040
#define  B_FSPI_EN         (1u << 19)
#define  B_EN_SIC          (1u << 12)
#define  B_WLRFE_4_5_EN    (1u << 2)
#define R_LED_CFG          0x004C
#define  B_PAPE_SEL_EN     (1u << 25)
#define  B_LNAON_SEL_EN    (1u << 26)
#define R_PAD_CTRL1        0x0064
#define  B_PAPE_WLBT_SEL   (1u << 29)
#define  B_LNAON_WLBT_SEL  (1u << 28)
#define R_HCI_OPT_CTRL     0x0074
#define  B_USB_SUS_DIS     (1u << 8)
#define R_MCUFW_CTRL       0x0080
#define  B_BOOT_FSPI_EN    (1u << 20)
#define  B_FW_DL_EN        (1u << 0)
#define R_WLRF1            0x00EC
#define  B_WLRF1_BBRF_EN   (7u << 24)
#define R_SYS_CFG1         0x00F0
#define  B_RTL_ID          (1u << 23)
#define  B_RF_TYPE_ID      (1u << 27)
#define  M_CHIP_VER        (0xfu << 12)
#define  S_CHIP_VER        12
#define R_SYS_STATUS1      0x00F4
#define R_CR               0x0100
#define  B_ENSWBCN         (1u << 8)
#define  B_TXDMA_EN        (1u << 2)
#define  B_HCI_TXDMA_EN    (1u << 0)
#define  B_HCI_RXDMA_EN    (1u << 1)
#define  B_RXDMA_EN        (1u << 3)
#define  B_PROTOCOL_EN     (1u << 4)
#define  B_SCHEDULE_EN     (1u << 5)
#define  B_MACTXEN         (1u << 6)
#define  B_MACRXEN         (1u << 7)
#define R_CR_EXT           0x1100
#define R_CPU_DMEM_CON     0x1080
#define  B_WL_PLATFORM_RST (1u << 16)
#define  B_DDMA_EN         (1u << 8)

/* PCIe interface block (rtw88 pci.h) */
#define R_PCI_CTRL         0x0300
#define  B_RST_TRXDMA_INTF (1u << 20)
#define  B_RX_TAG_EN       (1u << 15)
#define R_DBI_WDATA_V1     0x03E8
#define R_DBI_RDATA_V1     0x03EC
#define R_DBI_FLAG_V1      0x03F0
#define  B_DBI_RFLAG       (1u << 17)
#define  B_DBI_WFLAG       (1u << 16)
#define  M_DBI_WREN        (0xfu << 12)
#define  S_DBI_WREN        12
#define  M_DBI_ADDR        (0x3ffu << 2)
#define  S_DBI_ADDR        2
#define R_MDIO_V1          0x03F4
#define R_PCIE_MIX_CFG     0x03F8
#define  M_MDIO_ADDR       0x1fu
#define  B_MDIO_WFLAG      (1u << 5)
#define MDIO_PG_SIZE       32u
#define MDIO_PG_OFFS_G2    2u
#define PCI_WR_RETRY_CNT   20u

/* rpwm/cpwm mailboxes for the PCIe wcpu-3081 parts (rtw88 main.c) */
#define R_RPWM             0x03D9
#define  B_RPWM_TOGGLE     (1u << 7)

/* 8822C chip parameters (rtw8822c.c: rtw8822c_hw_spec) */
#define CHIP_PHY_EFUSE_SIZE   512u
#define CHIP_LOG_EFUSE_SIZE   768u
#define CHIP_PTCT_EFUSE_SIZE  124u
#define CHIP_SYS_FUNC_EN      0xD8u
#define CHIP_FW_MAGIC_PRESENT 0xC078u   /* REG_MCUFW_CTRL: FW still loaded */

/* Logical EFUSE field offsets, from struct rtw8822c_efuse (rtw8822c.h):
 * the 4-byte rtl_id + vendor block runs to 0x0f, the four 42-byte TX power
 * index tables occupy 0x10..0xb7, and the PCIe identity union starts at
 * 0x120, so its first member (the permanent MAC) sits at 0x120. */
#define EF_CHANNEL_PLAN    0xb8
#define EF_XTAL_K          0xb9
#define EF_RF_BOARD_OPT    0xc1
#define EF_RF_BT_SETTING   0xc3
#define EF_RFE_OPTION      0xca
#define EF_PATH_A_THERMAL  0xd0
#define EF_PATH_B_THERMAL  0xd1
#define EF_PCIE_MAC_ADDR   0x120
#define XCAP_MASK          0x7fu

/* power-sequence command encoding */
#define PWR_CUT_ALL        0xFFu
#define PWR_INTF_SDIO      (1u << 0)
#define PWR_INTF_USB       (1u << 1)
#define PWR_INTF_PCI       (1u << 2)
#define PWR_INTF_ALL       (PWR_INTF_SDIO | PWR_INTF_USB | PWR_INTF_PCI | (1u << 3))
#define PWR_ADDR_MAC       0u
#define PWR_ADDR_SDIO      3u
#define PWR_CMD_READ       0u
#define PWR_CMD_WRITE      1u
#define PWR_CMD_POLLING    2u
#define PWR_CMD_DELAY      3u
#define PWR_CMD_END        4u
#define PWR_POLLING_CNT    20000u
#define SDIO_LOCAL_OFFSET  0x10000000u

typedef struct {
	uint16_t offset;
	uint8_t  cut_mask;
	uint8_t  intf_mask;
	uint8_t  base;
	uint8_t  cmd;
	uint8_t  mask;
	uint8_t  value;
} pwr_cmd_t;

/* card_enable_flow_8822c: trans_carddis_to_cardemu + trans_cardemu_to_act */
static const pwr_cmd_t _pwr_dis_to_emu[] = {
	{0x0086, PWR_CUT_ALL, PWR_INTF_SDIO, PWR_ADDR_SDIO, PWR_CMD_WRITE,   (1u<<0), 0},
	{0x0086, PWR_CUT_ALL, PWR_INTF_SDIO, PWR_ADDR_SDIO, PWR_CMD_POLLING, (1u<<1), (1u<<1)},
	{0x002E, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<2), (1u<<2)},
	{0x002D, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), 0},
	{0x007F, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7), 0},
	{0x004A, PWR_CUT_ALL, PWR_INTF_USB,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), 0},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<3)|(1u<<4)|(1u<<7), 0},
	{0xFFFF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_END,     0, 0},
};

static const pwr_cmd_t _pwr_emu_to_act[] = {
	{0x0000, PWR_CUT_ALL, PWR_INTF_USB,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<5), 0},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<4)|(1u<<3)|(1u<<2), 0},
	{0x0075, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), (1u<<0)},
	{0x0006, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_POLLING, (1u<<1), (1u<<1)},
	{0x0075, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), 0},
	{0xFF1A, PWR_CUT_ALL, PWR_INTF_USB,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0},
	{0x002E, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<3), 0},
	{0x0006, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), (1u<<0)},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<4)|(1u<<3), 0},
	{0x1018, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<2), (1u<<2)},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), (1u<<0)},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_POLLING, (1u<<0), 0},
	{0x0074, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<5), (1u<<5)},
	{0x0071, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<4), 0},
	{0x0062, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7)|(1u<<6)|(1u<<5),
	                                                      (1u<<7)|(1u<<6)|(1u<<5)},
	{0x0061, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7)|(1u<<6)|(1u<<5), 0},
	{0x001F, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7)|(1u<<6), (1u<<7)},
	{0x00EF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7)|(1u<<6), (1u<<7)},
	{0x1045, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<4), (1u<<4)},
	{0x0010, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<2), (1u<<2)},
	{0x1064, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<1), (1u<<1)},
	{0xFFFF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_END,     0, 0},
};

/* card_disable_flow_8822c: trans_act_to_cardemu + trans_cardemu_to_carddis */
static const pwr_cmd_t _pwr_act_to_emu[] = {
	{0x0093, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<3), 0},
	{0x001F, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0},
	{0x00EF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0},
	{0x1045, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<4), 0},
	{0xFF1A, PWR_CUT_ALL, PWR_INTF_USB,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0x30},
	{0x0049, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<1), 0},
	{0x0006, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), (1u<<0)},
	{0x0002, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<1), 0},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<1), (1u<<1)},
	{0x0005, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_POLLING, (1u<<1), 0},
	{0x0000, PWR_CUT_ALL, PWR_INTF_USB|PWR_INTF_SDIO, PWR_ADDR_MAC, PWR_CMD_WRITE, (1u<<5), (1u<<5)},
	{0xFFFF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_END,     0, 0},
};

static const pwr_cmd_t _pwr_emu_to_dis[] = {
	{0x0005, PWR_CUT_ALL, PWR_INTF_SDIO, PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7), (1u<<7)},
	{0x0007, PWR_CUT_ALL, PWR_INTF_USB|PWR_INTF_SDIO, PWR_ADDR_MAC, PWR_CMD_WRITE, 0xFF, 0x00},
	{0x0067, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<5), 0},
	{0x004A, PWR_CUT_ALL, PWR_INTF_USB,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<0), 0},
	{0x0081, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<7)|(1u<<6), 0},
	{0x0090, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<1), 0},
	{0x0092, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0x20},
	{0x0093, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   0xFF, 0x04},
	{0x0005, PWR_CUT_ALL, PWR_INTF_USB|PWR_INTF_SDIO, PWR_ADDR_MAC, PWR_CMD_WRITE,
	                                                      (1u<<3)|(1u<<4), (1u<<3)},
	{0x0005, PWR_CUT_ALL, PWR_INTF_PCI,  PWR_ADDR_MAC,  PWR_CMD_WRITE,   (1u<<2), (1u<<2)},
	{0x0086, PWR_CUT_ALL, PWR_INTF_SDIO, PWR_ADDR_SDIO, PWR_CMD_WRITE,   (1u<<0), (1u<<0)},
	{0xFFFF, PWR_CUT_ALL, PWR_INTF_ALL,  PWR_ADDR_MAC,  PWR_CMD_END,     0, 0},
};

/* ------------------------------------------------------------------ */
/*  instance                                                          */
/* ------------------------------------------------------------------ */

/* Above the user half, next to the kernel's device windows: the mapping
 * must not collide with the heap (see the same note in nvme.c). */
#define WIFI_BAR_VA     0x5410000000ULL
#define WIFI_BAR_MAP    0x10000u

static bsp_wifi_t _dev;
static uintptr_t _bar;

/* ------------------------------------------------------------------ */
/*  short waits                                                       */
/* ------------------------------------------------------------------ */

static inline uint64_t _ticks(void) {
	uint64_t v;
	__asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
	return v;
}

static uint64_t _tick_hz(void) {
	static uint64_t hz;
	if (hz == 0)
		__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
	return hz;
}

static uint32_t lowbit(uint32_t v) {
	uint32_t i = 0;

	while (i < 32 && !(v & (1u << i)))
		i++;
	return i;
}

static void _udelay(uint32_t us) {
	uint64_t hz = _tick_hz();
	uint64_t until = _ticks() + (hz / 1000000u) * us + 1;
	while (_ticks() < until)
		__asm__ volatile("yield");
}

/* Millisecond waits; usleep() is tick-quantised, which is fine here. */
static void mdelay(uint32_t ms) {
	usleep(ms * 1000u);
}

/* ------------------------------------------------------------------ */
/*  register access                                                   */
/* ------------------------------------------------------------------ */

uint8_t bsp_wifi_rb(uint32_t off) {
	return *(volatile uint8_t*)(_bar + off);
}

uint16_t bsp_wifi_rw(uint32_t off) {
	if (off & 1u)
		return (uint16_t)bsp_wifi_rb(off) |
				((uint16_t)bsp_wifi_rb(off + 1) << 8);
	return *(volatile uint16_t*)(_bar + off);
}

uint32_t bsp_wifi_rl(uint32_t off) {
	if (off & 3u) {
		uint32_t v = 0;
		for (uint32_t i = 0; i < 4; i++)
			v |= (uint32_t)bsp_wifi_rb(off + i) << (8 * i);
		return v;
	}
	return *(volatile uint32_t*)(_bar + off);
}

void bsp_wifi_wb(uint32_t off, uint8_t v) {
	*(volatile uint8_t*)(_bar + off) = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

void bsp_wifi_ww(uint32_t off, uint16_t v) {
	if (off & 1u) {
		bsp_wifi_wb(off, (uint8_t)v);
		bsp_wifi_wb(off + 1, (uint8_t)(v >> 8));
		return;
	}
	*(volatile uint16_t*)(_bar + off) = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

void bsp_wifi_wl(uint32_t off, uint32_t v) {
	if (off & 3u) {
		for (uint32_t i = 0; i < 4; i++)
			bsp_wifi_wb(off + i, (uint8_t)(v >> (8 * i)));
		return;
	}
	*(volatile uint32_t*)(_bar + off) = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

void bsp_wifi_wb_set(uint32_t off, uint8_t set) {
	bsp_wifi_wb(off, (uint8_t)(bsp_wifi_rb(off) | set));
}

void bsp_wifi_wb_clr(uint32_t off, uint8_t clr) {
	bsp_wifi_wb(off, (uint8_t)(bsp_wifi_rb(off) & ~clr));
}

void bsp_wifi_wl_set(uint32_t off, uint32_t set) {
	bsp_wifi_wl(off, bsp_wifi_rl(off) | set);
}

void bsp_wifi_wl_clr(uint32_t off, uint32_t clr) {
	bsp_wifi_wl(off, bsp_wifi_rl(off) & ~clr);
}

/* mask is a field mask; val is the unshifted field value (rtw88 semantics) */
void bsp_wifi_wl_mask(uint32_t off, uint32_t mask, uint32_t val) {
	uint32_t shift = 0;
	while (shift < 32 && !(mask & (1u << shift)))
		shift++;
	bsp_wifi_wl(off, (bsp_wifi_rl(off) & ~mask) | ((val << shift) & mask));
}

void bsp_wifi_ww_mask(uint32_t off, uint16_t mask, uint16_t val) {
	uint32_t shift = 0;
	while (shift < 16 && !(mask & (1u << shift)))
		shift++;
	bsp_wifi_ww(off, (uint16_t)((bsp_wifi_rw(off) & ~mask) |
			(((uint32_t)val << shift) & mask)));
}

/* Poll a register until (reg & mask) == (want & mask).  One iteration is a
 * PCIe round trip, so the budget counts accesses, not timer ticks. */
static int _poll_bit(uint32_t off, uint32_t mask, uint32_t want, uint32_t cnt) {
	uint32_t i;
	for (i = 0; i < cnt; i++) {
		if ((bsp_wifi_rl(off) & mask) == (want & mask))
			return 0;
		_udelay(50);
	}
	return -1;
}

/* Byte-wide poll: the power sequence works on single registers and must not
 * read past them (rtw88 uses rtw_read8 there too). */
static int _poll_byte(uint32_t off, uint8_t mask, uint8_t want, uint32_t cnt) {
	uint32_t i;
	for (i = 0; i < cnt; i++) {
		if ((bsp_wifi_rb(off) & mask) == (want & mask))
			return 0;
		_udelay(50);
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/*  DBI / MDIO indirect access                                        */
/* ------------------------------------------------------------------ */

/*
 * The endpoint exposes its own PCI config space (DBI) and an MDIO bus to the
 * PHY through four MMIO registers; there is no path to them from the host
 * config space, so the link tuning tables have to go this way.
 */
int bsp_wifi_dbi_write8(uint16_t addr, uint8_t v) {
	uint16_t remainder = (uint16_t)(addr & ~(M_DBI_WREN | M_DBI_ADDR));
	uint16_t write_addr = (uint16_t)(addr & M_DBI_ADDR);
	write_addr |= (uint16_t)((((uint32_t)(1u << remainder)) << S_DBI_WREN) & M_DBI_WREN);
	uint8_t flag;
	uint32_t cnt;

	bsp_wifi_wb(R_DBI_WDATA_V1 + remainder, v);
	bsp_wifi_ww(R_DBI_FLAG_V1, write_addr);
	bsp_wifi_wb(R_DBI_FLAG_V1 + 2, (uint8_t)(B_DBI_WFLAG >> 16));
	for (cnt = 0; cnt < PCI_WR_RETRY_CNT; cnt++) {
		flag = bsp_wifi_rb(R_DBI_FLAG_V1 + 2);
		if (flag == 0)
			return 0;
		_udelay(10);
	}
	klog("orin wifi: DBI write timeout addr=%04x flag=%02x\n", addr, flag);
	return -1;
}

int bsp_wifi_dbi_read8(uint16_t addr, uint8_t* out) {
	uint16_t read_addr = (uint16_t)(addr & M_DBI_ADDR);
	uint8_t flag;
	uint32_t cnt;

	bsp_wifi_ww(R_DBI_FLAG_V1, read_addr);
	bsp_wifi_wb(R_DBI_FLAG_V1 + 2, (uint8_t)(B_DBI_RFLAG >> 16));
	for (cnt = 0; cnt < PCI_WR_RETRY_CNT; cnt++) {
		flag = bsp_wifi_rb(R_DBI_FLAG_V1 + 2);
		if (flag == 0) {
			*out = bsp_wifi_rb(R_DBI_RDATA_V1 + (addr & 3u));
			return 0;
		}
		_udelay(10);
	}
	klog("orin wifi: DBI read timeout addr=%04x flag=%02x\n", addr, flag);
	return -1;
}

int bsp_wifi_mdio_write(uint16_t addr, uint16_t v, int g1) {
	uint8_t page;
	uint32_t wflag;
	uint32_t cnt;

	bsp_wifi_ww(R_MDIO_V1, v);
	page = (uint8_t)(addr < MDIO_PG_SIZE ? 0 : 1);
	page += (uint8_t)(g1 ? 0 : MDIO_PG_OFFS_G2);
	bsp_wifi_wb(R_PCIE_MIX_CFG, (uint8_t)(addr & M_MDIO_ADDR));
	bsp_wifi_wb(R_PCIE_MIX_CFG + 3, page);
	bsp_wifi_wl_mask(R_PCIE_MIX_CFG, B_MDIO_WFLAG, 1);
	for (cnt = 0; cnt < PCI_WR_RETRY_CNT; cnt++) {
		wflag = (bsp_wifi_rl(R_PCIE_MIX_CFG) & B_MDIO_WFLAG) >> 5;
		if (wflag == 0)
			return 0;
		_udelay(10);
	}
	klog("orin wifi: MDIO write timeout addr=%04x\n", addr);
	return -1;
}

/* ------------------------------------------------------------------ */
/*  attach                                                            */
/* ------------------------------------------------------------------ */

static int _bar_map(uint64_t phys, uint32_t size) {
	uint32_t map = size < WIFI_BAR_MAP ? size : WIFI_BAR_MAP;
	ewokos_addr_t ret = syscall3(SYS_MEM_MAP, (ewokos_addr_t)WIFI_BAR_VA,
			(ewokos_addr_t)phys, (ewokos_addr_t)map);
	if (ret != (ewokos_addr_t)WIFI_BAR_VA) {
		klog("orin wifi: BAR map failed phys=%llx size=%u\n",
				(unsigned long long)phys, map);
		return -1;
	}
	_bar = (uintptr_t)WIFI_BAR_VA;
	return 0;
}

static uint8_t _cut_to_mask(uint8_t cut) {
	return (uint8_t)(1u << (cut + 1));
}

int bsp_wifi_attach(unsigned flags) {
	orin_pcie_dev_t ep;
	const char *how;

	memset(&_dev, 0, sizeof(_dev));

	/*
	 * Cold-own the slot.  Inheriting the firmware state cannot work here:
	 * measured on the Orin Nano devkit, UEFI leaves every PCIe power
	 * partition (PCIEX1A/4BB/8B) off after ExitBootServices, so there is no
	 * trained link and no window to reuse.  The inherit probe is kept first
	 * because it is free when the domain happens to stay on.
	 */
	if (!(flags & BSP_WIFI_OWN_COLD) && bsp_pcie_inherit(ORIN_PCIE_CTL_C1) == 0) {
		_dev.inherited = 1;
		how = "inherit";
	} else if (bsp_pcie_cold_own(ORIN_PCIE_CTL_C1) == 0) {
		how = "cold-own";
	} else {
		klog("orin wifi: PCIe C1 down (no link, empty Key-E slot?)\n");
		return -1;
	}

	if (bsp_pcie_find_device(ORIN_PCIE_CTL_C1, ORIN_RTL8822CE_VENDOR,
				ORIN_RTL8822CE_DEVICE, &ep) != 0 &&
			bsp_pcie_find_device(ORIN_PCIE_CTL_C1, ORIN_RTL8822CE_VENDOR,
				0xc82f, &ep) != 0) {
		klog("orin wifi: RTL8822CE not found after %s\n", how);
		return -1;
	}
	_dev.vendor = ep.vendor_id;
	_dev.device = ep.device_id;
	_dev.bus = ep.bus;
	_dev.dev = ep.dev;
	_dev.bar_phys = ep.bar0_phys;   /* first MEM BAR = BAR2 (64-bit) */
	_dev.bar_size = ep.bar0_size;
	_dev.link_speed = ep.link_speed;
	_dev.link_width = ep.link_width;
	klog("orin wifi: %s %04x:%04x @%02x:%02x.0 BAR2 phys=%llx size=%x "
			"cmd=%04x link=gen%u x%u\n", how,
			_dev.vendor, _dev.device, _dev.bus, _dev.dev,
			(unsigned long long)_dev.bar_phys, _dev.bar_size,
			ep.command, _dev.link_speed, _dev.link_width);

	if (_bar_map(_dev.bar_phys, _dev.bar_size ? _dev.bar_size : WIFI_BAR_MAP) != 0)
		return -1;

	/*
	 * The chip answers through the mapped window: a dead link or a
	 * missing iATU reads back all-ones.  REG_SYS_CFG1 carries the chip
	 * version, the RF path count and the RTL id.
	 */
	_dev.sys_cfg1 = bsp_wifi_rl(R_SYS_CFG1);
	if (_dev.sys_cfg1 == 0xffffffffu || _dev.sys_cfg1 == 0) {
		klog("orin wifi: BAR read dead (sys_cfg1=%08x) - window or "
				"link not usable\n", _dev.sys_cfg1);
		return -1;
	}
	_dev.cut_version = (uint8_t)((_dev.sys_cfg1 & M_CHIP_VER) >> S_CHIP_VER);
	_dev.rf_path_num = (_dev.sys_cfg1 & B_RF_TYPE_ID) ? 2 : 1;
	_dev.cr_after = bsp_wifi_rl(R_CR);
	_dev.mcufw = bsp_wifi_rw(R_MCUFW_CTRL);
	klog("orin wifi: RTL%04x cut=%c rf=%uT fw_ctrl=%04x cr=%08x%s\n",
			_dev.device, 'A' + _dev.cut_version, _dev.rf_path_num,
			_dev.mcufw, _dev.cr_after,
			(_dev.mcufw == CHIP_FW_MAGIC_PRESENT) ? " [fw present]" : "");
	return 0;
}

void bsp_wifi_detach(void) {
	_bar = 0;
	memset(&_dev, 0, sizeof(_dev));
}

/* ------------------------------------------------------------------ */
/*  MAC power sequence                                                */
/* ------------------------------------------------------------------ */

static int _pwr_sub_seq(const pwr_cmd_t* seq, uint8_t intf_mask, uint8_t cut_mask) {
	for (const pwr_cmd_t* c = seq; c->cmd != PWR_CMD_END; c++) {
		if (!(c->intf_mask & intf_mask) || !(c->cut_mask & cut_mask))
			continue;
		/* SDIO-local accesses do not exist behind this interface. */
		if (c->base == PWR_ADDR_SDIO)
			continue;
		uint32_t off = c->offset;
		switch (c->cmd) {
		case PWR_CMD_WRITE: {
			uint8_t v = bsp_wifi_rb(off);
			v = (uint8_t)((v & ~c->mask) | (c->value & c->mask));
			bsp_wifi_wb(off, v);
			break;
		}
		case PWR_CMD_POLLING:
			if (_poll_byte(off, c->mask, c->value, PWR_POLLING_CNT) != 0) {
				klog("orin wifi: power seq poll timeout "
						"off=%x mask=%x val=%x\n",
						off, c->mask, c->value);
				return -1;
			}
			break;
		default:
			break;
		}
	}
	return 0;
}

static int _pwr_seq(const pwr_cmd_t* const* seqs) {
	uint8_t cut_mask = _cut_to_mask(_dev.cut_version);
	for (int i = 0; seqs[i] != NULL; i++)
		if (_pwr_sub_seq(seqs[i], PWR_INTF_PCI, cut_mask) != 0)
			return -1;
	return 0;
}

/* rtw_mac_pre_system_cfg(): unblock the power switches, own the WL pins,
 * and leave BB/RF down until the sequence brings them up. */
static void _pre_system_cfg(void) {
	bsp_wifi_wb(R_RSV_CTRL, 0);
	bsp_wifi_wl_set(R_HCI_OPT_CTRL, B_USB_SUS_DIS);

	uint32_t v = bsp_wifi_rl(R_PAD_CTRL1);
	bsp_wifi_wl(R_PAD_CTRL1, v | B_PAPE_WLBT_SEL | B_LNAON_WLBT_SEL);
	v = bsp_wifi_rl(R_LED_CFG);
	bsp_wifi_wl(R_LED_CFG, v & ~(B_PAPE_SEL_EN | B_LNAON_SEL_EN));
	v = bsp_wifi_rl(R_GPIO_MUXCFG);
	bsp_wifi_wl(R_GPIO_MUXCFG, v | B_WLRFE_4_5_EN);

	uint8_t f = (uint8_t)(bsp_wifi_rb(R_SYS_FUNC_EN) & ~(B_FEN_BB_RSTB | B_FEN_BB_GLB_RST));
	bsp_wifi_wb(R_SYS_FUNC_EN, f);
	uint8_t r = (uint8_t)(bsp_wifi_rb(R_RF_CTRL) & ~(B_RF_SDM_RSTB | B_RF_RSTB | B_RF_EN));
	bsp_wifi_wb(R_RF_CTRL, r);
	v = bsp_wifi_rl(R_WLRF1);
	bsp_wifi_wl(R_WLRF1, v & ~B_WLRF1_BBRF_EN);
}

/* rtw_mac_init_system_cfg(): WL platform reset released, DDMA on, the
 * 8822C function-enable set, and boot-from-flash disabled. */
static void _init_system_cfg(void) {
	bsp_wifi_wl(R_CPU_DMEM_CON, bsp_wifi_rl(R_CPU_DMEM_CON) |
			B_WL_PLATFORM_RST | B_DDMA_EN);
	bsp_wifi_wb_set(R_SYS_FUNC_EN + 1, CHIP_SYS_FUNC_EN);
	uint8_t v8 = (uint8_t)((bsp_wifi_rb(R_CR_EXT + 3) & 0xf0u) | 0x0cu);
	bsp_wifi_wb(R_CR_EXT + 3, v8);

	uint32_t fw = bsp_wifi_rl(R_MCUFW_CTRL);
	if (fw & B_BOOT_FSPI_EN) {
		bsp_wifi_wl(R_MCUFW_CTRL, fw & ~B_BOOT_FSPI_EN);
		uint32_t mux = bsp_wifi_rl(R_GPIO_MUXCFG) & ~B_FSPI_EN;
		bsp_wifi_wl(R_GPIO_MUXCFG, mux);
	}
}

static int _power_switch(int on) {
	/* A firmware that is still resident must be rung out of its
	 * power-saving state before the sequence, or the poll below hangs. */
	if (bsp_wifi_rw(R_MCUFW_CTRL) == CHIP_FW_MAGIC_PRESENT) {
		uint8_t rpwm = (uint8_t)(bsp_wifi_rb(R_RPWM) ^ B_RPWM_TOGGLE);
		bsp_wifi_wb(R_RPWM, (uint8_t)(rpwm & B_RPWM_TOGGLE));
	}

	uint8_t cr = bsp_wifi_rb(R_CR);
	int cur_on = (cr != 0xea);
	if (on == cur_on)
		return 1;                       /* already in that state */

	static const pwr_cmd_t* const _on[] = { _pwr_dis_to_emu, _pwr_emu_to_act, NULL };
	static const pwr_cmd_t* const _off[] = { _pwr_act_to_emu, _pwr_emu_to_dis, NULL };
	return _pwr_seq(on ? _on : _off);
}

int bsp_wifi_power_on(void) {
	if (_bar == 0)
		return -1;
	_pre_system_cfg();
	int r = _power_switch(1);
	if (r == 1) {                       /* was already active */
		_power_switch(0);
		_pre_system_cfg();
		r = _power_switch(1);
	}
	if (r != 0) {
		klog("orin wifi: MAC power-on failed (%d)\n", r);
		return -1;
	}
	_init_system_cfg();
	_dev.powered = 1;
	_dev.cr_after = bsp_wifi_rl(R_CR);
	_dev.mcufw = bsp_wifi_rw(R_MCUFW_CTRL);
	klog("orin wifi: MAC active cr=%02x sys_func_en=%04x mcufw=%04x "
			"cpu_clk=%u\n", bsp_wifi_rb(R_CR), bsp_wifi_rw(R_SYS_FUNC_EN),
			_dev.mcufw, (bsp_wifi_rl(R_SYS_CLK_CTRL) >> 14) & 1u);
	return 0;
}

void bsp_wifi_power_off(void) {
	if (_bar == 0)
		return;
	if (_power_switch(0) == 0)
		klog("orin wifi: MAC powered down (cr=%02x)\n", bsp_wifi_rb(R_CR));
	_dev.powered = 0;
}

/* ------------------------------------------------------------------ */
/*  EFUSE                                                             */
/* ------------------------------------------------------------------ */

static void _ldo25(int enable) {
	if (enable)
		bsp_wifi_wb_set(R_ANAPARLDO_POW, B_LDOE25_PON);
	else
		bsp_wifi_wb_clr(R_ANAPARLDO_POW, B_LDOE25_PON);
}

/*
 * rtw_dump_physical_efuse_map(): program the address, set the load bit and
 * wait for the done flag.  The whole 512-byte array is read once and kept;
 * the logical map is then decoded from it (no further bus traffic per byte).
 */
static int _dump_phys_efuse(uint8_t* map) {
	bsp_wifi_wl_mask(R_LDO_EFUSE_CTRL, M_EFUSE_BANK_SEL, 0);   /* wifi bank */
	_ldo25(0);

	uint32_t ctl = bsp_wifi_rl(R_EFUSE_CTRL);
	for (uint32_t addr = 0; addr < CHIP_PHY_EFUSE_SIZE; addr++) {
		ctl &= ~((uint32_t)M_EF_DATA | ((uint32_t)M_EF_ADDR << S_EF_ADDR));
		ctl |= ((addr & M_EF_ADDR) << S_EF_ADDR);
		bsp_wifi_wl(R_EFUSE_CTRL, ctl & ~B_EF_FLAG);
		if (_poll_bit(R_EFUSE_CTRL, B_EF_FLAG, B_EF_FLAG, 4000u) != 0) {
			klog("orin wifi: efuse load timeout at %u\n", addr);
			return -1;
		}
		map[addr] = (uint8_t)(bsp_wifi_rl(R_EFUSE_CTRL) & M_EF_DATA);
	}
	return 0;
}

#define INVALID_HDR(h1, h2)   ((h1) == 0xff || ((((h1) & 0x1f) == 0xf) && (h2) == 0xff))

int bsp_wifi_efuse_read8(uint16_t addr, uint8_t* out) {
	uint32_t ctl = bsp_wifi_rl(R_EFUSE_CTRL);
	ctl &= ~((uint32_t)M_EF_DATA | ((uint32_t)M_EF_ADDR << S_EF_ADDR));
	ctl |= (((uint32_t)addr) & M_EF_ADDR) << S_EF_ADDR;
	bsp_wifi_wl(R_EFUSE_CTRL, ctl & ~B_EF_FLAG);
	if (_poll_bit(R_EFUSE_CTRL, B_EF_FLAG, B_EF_FLAG, 4000u) != 0) {
		*out = 0xff;
		return -1;
	}
	*out = (uint8_t)(bsp_wifi_rl(R_EFUSE_CTRL) & M_EF_DATA);
	return 0;
}

/* physical -> logical word-block expansion (rtw_dump_logical_efuse_map) */
static int _dump_log_efuse(const uint8_t* phys, uint8_t* log,
		uint32_t* stop_at, uint32_t* high) {
	uint32_t phys_size = CHIP_PHY_EFUSE_SIZE - CHIP_PTCT_EFUSE_SIZE;
	uint32_t p, i;
	memset(log, 0xff, CHIP_LOG_EFUSE_SIZE);
	*stop_at = 0;
	*high = 0;

	for (p = 0; p < phys_size;) {
		uint8_t h1 = phys[p], h2 = phys[p + 1];
		if (INVALID_HDR(h1, h2))
			break;
		uint8_t blk, word_en;
		if ((h1 & 0x1f) == 0xf) {           /* 2-byte header */
			blk = (uint8_t)((((uint32_t)h2 & 0xf0u) >> 1) | (((uint32_t)h1 >> 5) & 7u));
			word_en = (uint8_t)(h2 & 0xf);
			p += 2;
		} else {                            /* 1-byte header */
			blk = (uint8_t)((h1 & 0xf0u) >> 4);
			word_en = (uint8_t)(h1 & 0xf);
			p += 1;
		}
		for (i = 0; i < 4; i++) {
			/*
			 * word_en bit set = that word was never written, so it
			 * is ABSENT from the physical stream and must not
			 * consume two bytes: the words that are present follow
			 * each other directly after the header.
			 */
			if (word_en & (1u << i))
				continue;
			uint32_t lidx = ((uint32_t)blk << 3) + ((uint32_t)i << 1);
			if (p + 1 > phys_size || lidx + 1 > CHIP_LOG_EFUSE_SIZE) {
				*stop_at = p;
				return -1;
			}
			log[lidx] = phys[p];
			log[lidx + 1] = phys[p + 1];
			if (lidx + 1 > *high)
				*high = lidx + 1;
			p += 2;
		}
	}
	*stop_at = p;
	return 0;
}

static int _mac_valid(const uint8_t* m) {
	int all0 = 1, allff = 1;
	for (int i = 0; i < 6; i++) {
		if (m[i] != 0x00) all0 = 0;
		if (m[i] != 0xff) allff = 0;
	}
	return !all0 && !allff && !(m[0] & 0x01);   /* unicast, programmed */
}

int bsp_wifi_efuse_load(void) {
	if (_bar == 0)
		return -1;

	/* EFUSE reads need the MAC out of card-disable; upstream does the
	 * whole dump right after the power-on sequence. */
	if (!_dev.powered && bsp_wifi_power_on() != 0)
		return -1;

	if (_dump_phys_efuse(_dev.efuse_phys) != 0)
		return -1;
	if (_dump_log_efuse(_dev.efuse_phys, _dev.efuse_log,
				&_dev.efuse_stop_phys, &_dev.efuse_log_high) != 0) {
		klog("orin wifi: efuse logical map malformed at phys %u\n",
				_dev.efuse_stop_phys);
		return -1;
	}
	const uint8_t* L = _dev.efuse_log;
	memcpy(_dev.mac, L + EF_PCIE_MAC_ADDR, 6);
	_dev.rfe_option   = L[EF_RFE_OPTION];
	_dev.crystal_cap  = L[EF_XTAL_K] & XCAP_MASK;
	_dev.channel_plan = L[EF_CHANNEL_PLAN];
	_dev.bt_setting   = L[EF_RF_BT_SETTING];
	_dev.thermal[0]   = L[EF_PATH_A_THERMAL];
	_dev.thermal[1]   = L[EF_PATH_B_THERMAL];
	_dev.efuse_loaded = 1;

	if (!_mac_valid(_dev.mac))
		klog("orin wifi: efuse MAC not valid (%02x:%02x:%02x:%02x:%02x:%02x)\n",
				_dev.mac[0], _dev.mac[1], _dev.mac[2],
				_dev.mac[3], _dev.mac[4], _dev.mac[5]);
	else
		klog("orin wifi: efuse ok mac=%02x:%02x:%02x:%02x:%02x:%02x "
				"rfe=%u xcap=%u plan=%02x bt=%02x therm=%u,%u\n",
				_dev.mac[0], _dev.mac[1], _dev.mac[2], _dev.mac[3],
				_dev.mac[4], _dev.mac[5], _dev.rfe_option,
				_dev.crystal_cap, _dev.channel_plan, _dev.bt_setting,
				_dev.thermal[0], _dev.thermal[1]);
	return 0;
}

/* ------------------------------------------------------------------ */
/*  firmware download: reserved-page TXBD + internal DDMA             */
/* ------------------------------------------------------------------ */

/*
 * The 8822C has no host-visible window into its instruction/data RAM, so the
 * image is pushed through the normal TX path instead: each chunk is written to
 * the chip's TX FIFO as a "reserved page" (beacon queue, one descriptor), and
 * the on-chip DMA engine (DDMA channel 0) copies it from the TX buffer into
 * imem/dmem/emem while accumulating a checksum.  When every section is in, the
 * CPU clock is switched back and the firmware raises its ready bits in
 * REG_MCUFW_CTRL.  Sequence and register fields follow rtw88's mac.c.
 */

#define R_TXDMA_PQ_MAP     0x010C
#define R_FIFOPAGE_CTRL_2  0x0204
#define R_TXDMA_STATUS     0x0210
#define R_RQPN_CTRL_2      0x022C
#define R_FIFOPAGE_INFO_1  0x0230
#define R_FWHW_TXQ_CTRL    0x0420
#define R_BCN_CTRL         0x0550
#define R_DDMA_CH0SA       0x1200
#define R_DDMA_CH0DA       0x1204
#define R_DDMA_CH0CTRL     0x1208
#define R_FW_DBG7          0x10FC
#define  B_FW_INIT_RDY     (1u << 15)
#define  B_FW_DW_RDY       (1u << 14)
#define  B_DMEM_CHKSUM_OK  (1u << 6)
#define  B_DMEM_DW_OK      (1u << 5)
#define  B_IMEM_CHKSUM_OK  (1u << 4)
#define  B_IMEM_DW_OK      (1u << 3)
#define  B_CHECK_SUM_OK    (B_IMEM_CHKSUM_OK | B_DMEM_CHKSUM_OK)
#define  B_CPU_CLK_SEL     (3u << 12)
#define  FW_READY          (B_FW_INIT_RDY | B_FW_DW_RDY | B_IMEM_DW_OK | \
                            B_DMEM_DW_OK | B_CHECK_SUM_OK)
#define  FW_READY_MASK     (0xffffu & ~B_CPU_CLK_SEL)
#define  M_DDMA_DLEN       0x3ffffu
#define  B_DDMA_OWN        (1u << 31)
#define  B_DDMA_CHKSUM_EN  (1u << 29)
#define  B_DDMA_CHKSUM_STS (1u << 27)
#define  B_DDMA_RESET_STS  (1u << 25)
#define  B_DDMA_CHKSUM_CNT (1u << 24)
#define  B_LD_RQPN         (1u << 31)
#define  B_TXPBCCNT_OWN    (1u << 15)

#define R_TXBD_DESA_BCNQ   0x0308
#define R_TXBD_BCN_WORK    0x0383
#define R_TXBD_RWPTR_CLR   0x039C
#define R_TXBD_H2CQ_CSR    0x1330
#define  B_H2CQ_FULL       (1u << 31)
#define  B_CLR_H2CQ_HOST   (1u << 16)
#define  B_CLR_H2CQ_HW     (1u << 8)
#define  B_PCI_BCNQ_FLAG   (1u << 4)

#define OCP_TXBUF_88XX     0x18780000u
#define OCP_DMEM_88XX      0x00200000u

#define TXPKT_DESC_SZ      48u
#define TXBUF_DESC_SZ      16u
#define DLFW_CHUNK         4096u
#define FW_HDR_SIZE        64u
#define FW_HDR_CHKSUM      8u

static uint8_t* _dlfw_ring;          /* one BCNQ entry: 2 buffer descriptors */
static uint64_t _dlfw_ring_phy;
static uint8_t* _dlfw_buf;           /* tx desc + chunk payload */
static uint64_t _dlfw_buf_phy;

static int _dlfw_alloc(void) {
	if (_dlfw_ring != NULL)
		return 0;
	ewokos_addr_t va = dma_alloc(TXBUF_DESC_SZ * 2u);
	if (va == 0)
		return -1;
	memset((void*)(uintptr_t)va, 0, TXBUF_DESC_SZ * 2u);
	_dlfw_ring = (uint8_t*)(uintptr_t)va;
	_dlfw_ring_phy = (uint64_t)dma_phy_addr(va);

	/* desc + the largest chunk we ever send */
	va = dma_alloc(TXPKT_DESC_SZ + DLFW_CHUNK + 64u);
	if (va == 0)
		return -1;
	_dlfw_buf = (uint8_t*)(uintptr_t)va;
	_dlfw_buf_phy = (uint64_t)dma_phy_addr(va);
	if (_dlfw_ring_phy == 0 || _dlfw_buf_phy == 0 ||
			(_dlfw_ring_phy | _dlfw_buf_phy) >> 32) {
		klog("orin wifi: download buffers not DMA32 (ring=%llx buf=%llx)\n",
				(unsigned long long)_dlfw_ring_phy,
				(unsigned long long)_dlfw_buf_phy);
		return -1;
	}
	return 0;
}

/* rtw_pci_reset_buf_desc() + rtw_pci_dma_reset(): hand the beacon ring to the
 * MAC and clear the read/write pointers.  The remaining queues stay at zero
 * until the data path (next stage) allocates them. */
static void _hci_setup(void) {
	uint8_t t = bsp_wifi_rb(R_PCI_CTRL + 3);
	bsp_wifi_wb(R_PCI_CTRL + 3, (uint8_t)(t | 0xf7));
	bsp_wifi_wl(R_TXBD_DESA_BCNQ, (uint32_t)_dlfw_ring_phy);
	bsp_wifi_wl(R_TXBD_RWPTR_CLR, 0xffffffffu);
	bsp_wifi_wl_set(R_TXBD_H2CQ_CSR, B_CLR_H2CQ_HOST | B_CLR_H2CQ_HW);
	bsp_wifi_wl_set(R_PCI_CTRL, B_RST_TRXDMA_INTF | B_RX_TAG_EN);
}

static void _wlan_cpu_enable(int enable) {
	if (enable) {
		bsp_wifi_wb_set(R_RSV_CTRL + 1, (uint8_t)B_WLMCU_IOIF);
		bsp_wifi_wb_set(R_SYS_FUNC_EN + 1, (uint8_t)B_FEN_CPUEN);
	} else {
		bsp_wifi_wb_clr(R_SYS_FUNC_EN + 1, (uint8_t)B_FEN_CPUEN);
		bsp_wifi_wb_clr(R_RSV_CTRL + 1, (uint8_t)B_WLMCU_IOIF);
	}
}

/* Write one chunk into the chip's TX FIFO through the reserved-page path. */
static int _send_rsvd_page(uint16_t pg_addr, const uint8_t* data, uint32_t size) {
	uint8_t bcn_bckp = bsp_wifi_rb(R_BCN_CTRL);
	uint8_t cr1 = bsp_wifi_rb(R_CR + 1);
	uint8_t txq2 = bsp_wifi_rb(R_FWHW_TXQ_CTRL + 2);
	uint16_t fifo2 = bsp_wifi_rw(R_FIFOPAGE_CTRL_2);
	uint32_t total = TXPKT_DESC_SZ + size;
	uint32_t psb = (total - 1u) / 128u + 1u;
	volatile uint8_t* bd = _dlfw_ring;
	int rc = 0;

	/* TX descriptor (rtw_tx_fill_tx_desc for a beacon-queue reserved page).
	 * PCIe does not need the txdesc checksum; only the USB/SDIO paths
	 * compute it in rtw88. */
	uint8_t* pkt = _dlfw_buf;
	memset(pkt, 0, TXPKT_DESC_SZ + size);
	uint32_t* w = (uint32_t*)pkt;
	w[0] = (size & 0xffffu) | (TXPKT_DESC_SZ << 16) | (1u << 26) | (1u << 31);
	w[1] = (16u << 8) | (7u << 16);                 /* qsel=beacon, rate_id=7 */
	w[3] = (1u << 8) | (1u << 10);                  /* use_rate, no fb */
	w[4] = 4u;                                       /* DESC_RATE6M */
	w[8] = 1u << 15;                                 /* en_hwseq */
	memcpy(pkt + TXPKT_DESC_SZ, data, size);
	__asm__ volatile("dsb sy" ::: "memory");

	/* buffer descriptor 0: the TX descriptor, 1: the payload */
	((volatile uint16_t*)bd)[0] = (uint16_t)TXPKT_DESC_SZ;
	((volatile uint16_t*)bd)[1] = (uint16_t)(psb | (1u << 15));
	((volatile uint32_t*)bd)[1] = (uint32_t)_dlfw_buf_phy;
	((volatile uint16_t*)(bd + 8))[0] = (uint16_t)size;
	((volatile uint16_t*)(bd + 8))[1] = 0;
	((volatile uint32_t*)(bd + 8))[1] = (uint32_t)(_dlfw_buf_phy + TXPKT_DESC_SZ);
	__asm__ volatile("dsb sy" ::: "memory");

	pg_addr = (uint16_t)((pg_addr & 0xfff) | (1u << 15));
	bsp_wifi_ww(R_FIFOPAGE_CTRL_2, pg_addr);
	bsp_wifi_wb_set(R_CR + 1, (uint8_t)(B_ENSWBCN >> 8));
	bsp_wifi_wb(R_BCN_CTRL, (uint8_t)((bcn_bckp & ~(1u << 3)) | (1u << 4)));
	bsp_wifi_wb(R_FWHW_TXQ_CTRL + 2, (uint8_t)(txq2 & ~(1u << 6)));

	/* kick the beacon queue */
	bsp_wifi_wb(R_TXBD_BCN_WORK, (uint8_t)(bsp_wifi_rb(R_TXBD_BCN_WORK) | B_PCI_BCNQ_FLAG));

	if (_poll_bit(R_FIFOPAGE_CTRL_2, 1u << 15, 1u << 15, 20000u) != 0) {
		klog("orin wifi: reserved page not latched (fifo2=%04x)\n",
				bsp_wifi_rw(R_FIFOPAGE_CTRL_2));
		rc = -1;
	}

	bsp_wifi_ww(R_FIFOPAGE_CTRL_2, (uint16_t)(fifo2 | (1u << 15)));
	bsp_wifi_wb(R_BCN_CTRL, bcn_bckp);
	bsp_wifi_wb(R_FWHW_TXQ_CTRL + 2, txq2);
	bsp_wifi_wb(R_CR + 1, cr1);
	return rc;
}

static int _iddma_enable(uint32_t src, uint32_t dst, uint32_t ctrl) {
	bsp_wifi_wl(R_DDMA_CH0SA, src);
	bsp_wifi_wl(R_DDMA_CH0DA, dst);
	bsp_wifi_wl(R_DDMA_CH0CTRL, ctrl);
	if (_poll_bit(R_DDMA_CH0CTRL, B_DDMA_OWN, 0, 20000u) != 0) {
		klog("orin wifi: DDMA stuck (ctrl=%08x)\n", bsp_wifi_rl(R_DDMA_CH0CTRL));
		return -1;
	}
	return 0;
}

static int _iddma_download(uint32_t src, uint32_t dst, uint32_t len, int first) {
	uint32_t ch0 = B_DDMA_CHKSUM_EN | B_DDMA_OWN;

	if (_poll_bit(R_DDMA_CH0CTRL, B_DDMA_OWN, 0, 20000u) != 0)
		return -1;
	ch0 |= (len & M_DDMA_DLEN);
	if (!first)
		ch0 |= B_DDMA_CHKSUM_CNT;
	return _iddma_enable(src, dst, ch0);
}

static int _check_fw_checksum(uint32_t dst) {
	uint8_t fw_ctrl = bsp_wifi_rb(R_MCUFW_CTRL);
	int imem = (dst < OCP_DMEM_88XX);

	if (bsp_wifi_rl(R_DDMA_CH0CTRL) & B_DDMA_CHKSUM_STS) {
		fw_ctrl |= (uint8_t)(imem ? B_IMEM_DW_OK : B_DMEM_DW_OK);
		fw_ctrl &= (uint8_t)~(imem ? B_IMEM_CHKSUM_OK : B_DMEM_CHKSUM_OK);
		bsp_wifi_wb(R_MCUFW_CTRL, fw_ctrl);
		klog("orin wifi: DDMA reported a bad checksum for dst=%08x\n", dst);
		return -1;
	}
	fw_ctrl |= (uint8_t)((imem ? (B_IMEM_DW_OK | B_IMEM_CHKSUM_OK)
			: (B_DMEM_DW_OK | B_DMEM_CHKSUM_OK)));
	bsp_wifi_wb(R_MCUFW_CTRL, fw_ctrl);
	return 0;
}

static int _dlfw_to_mem(const uint8_t* data, uint32_t src, uint32_t dst,
		uint32_t size) {
	uint32_t offset = 0, residue = size;
	int first = 1;
	int rc = 0;

	bsp_wifi_wl(R_DDMA_CH0CTRL, bsp_wifi_rl(R_DDMA_CH0CTRL) | B_DDMA_RESET_STS);
	while (residue > 0) {
		uint32_t pkt = residue >= DLFW_CHUNK ? DLFW_CHUNK : residue;
		if (_send_rsvd_page((uint16_t)(src >> 7), data + offset, pkt) != 0) {
			rc = -1;
			break;
		}
		if (_iddma_download(OCP_TXBUF_88XX + src + TXPKT_DESC_SZ,
					dst + offset, pkt, first) != 0) {
			rc = -1;
			break;
		}
		first = 0;
		offset += pkt;
		residue -= pkt;
	}
	if (rc == 0)
		rc = _check_fw_checksum(dst);
	return rc;
}

int bsp_wifi_fw_download(const uint8_t* data, uint32_t size) {
	struct {
		uint16_t signature;
		uint8_t  category, function;
		uint16_t version;
		uint8_t  subversion, subindex;
		uint32_t rsvd0;
		uint32_t feature;
		uint32_t stamp;
		uint32_t rsvd1;
		uint8_t  mem_usage;
		uint8_t  rsvd2[3];
		uint16_t h2c_fmt_ver;
		uint16_t rsvd3;
		uint32_t dmem_addr, dmem_size;
		uint32_t rsvd4, rsvd5;
		uint32_t imem_size, emem_size, emem_addr, imem_addr;
	} __attribute__((packed)) hdr;
	uint32_t dmem, imem, emem, total;
	/*
	 * rtw88 also parks the LTE-coexistence indirect register (ltecoex
	 * offset 0x38) across the download.  That block drives the modem
	 * arbiter this board has no use for, and the image comes up correctly
	 * without touching it, so the access is left out rather than adding an
	 * unverified indirect write at 0x1700 to the sequence.
	 */
	uint8_t bckp_hi0q, bckp_cr, bckp_fifo1[2], bckp_rqpn[4], bckp_bcn;
	uint32_t bckp_h2cq;
	int rc = -1;

	if (_bar == 0 || data == NULL || size < FW_HDR_SIZE)
		return -1;
	memcpy(&hdr, data, sizeof(hdr));
	if (hdr.signature != 0x8822) {
		klog("orin wifi: firmware signature %04x is not 8822\n", hdr.signature);
		return -1;
	}
	dmem = hdr.dmem_size + FW_HDR_CHKSUM;
	imem = hdr.imem_size + FW_HDR_CHKSUM;
	emem = (hdr.mem_usage & (1u << 4)) ? hdr.emem_size + FW_HDR_CHKSUM : 0;
	total = FW_HDR_SIZE + dmem + imem + emem;
	if (total != size) {
		klog("orin wifi: firmware size mismatch: file %u, header says %u\n",
				size, total);
		return -1;
	}
	if (_dlfw_alloc() != 0) {
		klog("orin wifi: download buffer allocation failed\n");
		return -1;
	}
	/* rtw_power_on() runs rtw_hci_setup() before anything else: the beacon
	 * ring address has to be in the MAC before the first reserved page is
	 * kicked, or the descriptor fetch reads garbage. */
	_hci_setup();

	klog("orin wifi: firmware %u.%u.%u feature=%08x dmem=%u imem=%u emem=%u\n",
			hdr.version, hdr.subversion, hdr.subindex, hdr.feature,
			dmem, imem, emem);

	/* the download maps the HIQ to the highest priority and takes the
	 * FIFO pages for itself; all of it is restored afterwards */
	bckp_hi0q = bsp_wifi_rb(R_TXDMA_PQ_MAP + 1);
	bckp_cr = bsp_wifi_rb(R_CR);
	bckp_h2cq = bsp_wifi_rl(R_TXBD_H2CQ_CSR);
	*(uint16_t*)bckp_fifo1 = bsp_wifi_rw(R_FIFOPAGE_INFO_1);
	*(uint32_t*)bckp_rqpn = bsp_wifi_rl(R_RQPN_CTRL_2) | B_LD_RQPN;
	bckp_bcn = bsp_wifi_rb(R_BCN_CTRL);

	_wlan_cpu_enable(0);
	bsp_wifi_wb(R_TXDMA_PQ_MAP + 1, (uint8_t)(3u << 6));     /* HIQ -> high */
	bsp_wifi_wb(R_CR, (uint8_t)(B_HCI_TXDMA_EN | B_TXDMA_EN));
	bsp_wifi_wl(R_TXBD_H2CQ_CSR, B_H2CQ_FULL);
	bsp_wifi_ww(R_FIFOPAGE_INFO_1, 0x200);
	bsp_wifi_wl(R_RQPN_CTRL_2, *(uint32_t*)bckp_rqpn);
	bsp_wifi_wb(R_BCN_CTRL, (uint8_t)((bckp_bcn & ~(1u << 3)) | (1u << 4)));

	/* pulse the WL platform reset with the CPU clock gated */
	bsp_wifi_wb_clr(R_CPU_DMEM_CON + 2, (uint8_t)(B_WL_PLATFORM_RST >> 16));
	bsp_wifi_wb_clr(R_SYS_CLK_CTRL + 1, (uint8_t)(B_CPU_CLK_EN >> 8));
	bsp_wifi_wb_set(R_CPU_DMEM_CON + 2, (uint8_t)(B_WL_PLATFORM_RST >> 16));
	bsp_wifi_wb_set(R_SYS_CLK_CTRL + 1, (uint8_t)(B_CPU_CLK_EN >> 8));

	uint16_t val = (uint16_t)((bsp_wifi_rw(R_MCUFW_CTRL) & 0x3800u) | B_FW_DL_EN);
	bsp_wifi_ww(R_MCUFW_CTRL, val);

	const uint8_t* body = data + FW_HDR_SIZE;
	uint32_t dst = hdr.dmem_addr & ~(1u << 31);
	do {
		if (_dlfw_to_mem(body, 0, dst, dmem) != 0)
			break;
		body += dmem;
		dst = hdr.imem_addr & ~(1u << 31);
		if (_dlfw_to_mem(body, 0, dst, imem) != 0)
			break;
		body += imem;
		if (emem) {
			dst = hdr.emem_addr & ~(1u << 31);
			if (_dlfw_to_mem(body, 0, dst, emem) != 0)
				break;
		}

		/* restore what the download borrowed */
		bsp_wifi_wb(R_TXDMA_PQ_MAP + 1, bckp_hi0q);
		bsp_wifi_wb(R_CR, bckp_cr);
		bsp_wifi_wl(R_TXBD_H2CQ_CSR, bckp_h2cq);
		bsp_wifi_ww(R_FIFOPAGE_INFO_1, *(uint16_t*)bckp_fifo1);
		bsp_wifi_wl(R_RQPN_CTRL_2, *(uint32_t*)bckp_rqpn & ~B_LD_RQPN);
		bsp_wifi_wb(R_BCN_CTRL, bckp_bcn);

		bsp_wifi_wl(R_TXDMA_STATUS, 1u << 2);            /* clear BTI_PAGE_OVF */
		uint16_t fw = bsp_wifi_rw(R_MCUFW_CTRL);
		if ((fw & B_CHECK_SUM_OK) == B_CHECK_SUM_OK)
			bsp_wifi_ww(R_MCUFW_CTRL,
					(uint16_t)((fw | B_FW_DW_RDY) & ~B_FW_DL_EN));

		_wlan_cpu_enable(1);

		/* the firmware raises its ready bits within a few ms */
		uint32_t tries;
		int ready = 0;
		for (tries = 0; tries < 100u; tries++) {
			if ((bsp_wifi_rl(R_MCUFW_CTRL) & FW_READY_MASK) == FW_READY) {
				ready = 1;
				break;
			}
			usleep(10000);
		}
		if (!ready) {
			uint32_t key = bsp_wifi_rl(R_FW_DBG7) & 0xffffff00u;
			klog("orin wifi: firmware not ready (mcufw=%04x want=%04x "
					"dbg7_key=%08x%s)\n", bsp_wifi_rw(R_MCUFW_CTRL),
					FW_READY, key,
					key == 0xfaaaa000u ? ": illegal fw key" : "");
			rc = -1;
			break;
		}
		_hci_setup();
		_dev.fw_loaded = 1;
		_dev.fw_ver = hdr.version;
		_dev.fw_subver = hdr.subversion;
		_dev.fw_subindex = hdr.subindex;
		_dev.fw_feature = hdr.feature;
		_dev.mcufw = bsp_wifi_rw(R_MCUFW_CTRL);
		klog("orin wifi: firmware running (mcufw=%04x version %u.%u.%u)\n",
				_dev.mcufw, hdr.version, hdr.subversion, hdr.subindex);
		rc = 0;
	} while (0);

	if (rc != 0) {
		bsp_wifi_wb_clr(R_MCUFW_CTRL, (uint8_t)B_FW_DL_EN);
		bsp_wifi_wb_set(R_SYS_FUNC_EN + 1, (uint8_t)B_FEN_CPUEN);
	}
	return rc;
}

int bsp_wifi_fw_load_file(const char* path) {
	uint8_t* buf;
	FILE* f;
	long len;
	size_t got;
	int rc;

	if (path == NULL)
		path = BSP_WIFI_FW_PATH;
	f = fopen(path, "rb");
	if (f == NULL) {
		klog("orin wifi: cannot open %s\n", path);
		return -1;
	}
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return -1;
	}
	len = ftell(f);
	if (len <= 0 || len > (1 << 20)) {
		klog("orin wifi: %s has an implausible size %ld\n", path, len);
		fclose(f);
		return -1;
	}
	rewind(f);
	buf = malloc((size_t)len);
	if (buf == NULL) {
		fclose(f);
		return -1;
	}
	got = fread(buf, 1, (size_t)len, f);
	fclose(f);
	if (got != (size_t)len) {
		klog("orin wifi: short read from %s (%zu of %ld)\n", path, got, len);
		free(buf);
		return -1;
	}
	rc = bsp_wifi_fw_download(buf, (uint32_t)len);
	free(buf);
	return rc;
}

/* ------------------------------------------------------------------ */
/*  HDMA rings: TXBD queues + the MPDU RXBD ring                       */
/* ------------------------------------------------------------------ */

/*
 * The chip walks two descriptor rings over PCIe.  Each TXBD entry is 16 bytes
 * = two buffer descriptors {u16 buf_size; u16 psb_len; u32 dma}: the first
 * points at the 48-byte TX packet descriptor, the second at the frame body
 * (they are one contiguous allocation, so the second is just +48).  Each RXBD
 * entry is 8 bytes {u16 buf_size; u16 total_pkt_size; u32 dma}; the hardware
 * stamps total_pkt_size with a rolling RX tag when the buffer is filled, which
 * is how the owner bit is implied rather than stored.
 *
 * Host and hardware exchange positions through one 32-bit index register per
 * queue: [11:0] is the host pointer (written), [27:16] the hardware pointer
 * (read).  Rings live in the non-cacheable DMA pool, like the Ethernet
 * driver's, so no cache maintenance is needed and every descriptor read is
 * current.
 */

#define TXBD_ENT_SZ      16u
#define RXBD_ENT_SZ      8u
#define RX_PKT_DESC_SZ   24u          /* chip->rx_pkt_desc_sz for 8822C */
#define RX_RING_N        128u
#define RX_BUF_SZ        2048u
#define TRX_BD_IDX_MASK  0xfff

#define R_BD_DESA_BCN    0x0308
#define R_BD_DESA_MGMT   0x0310
#define R_BD_DESA_VOQ    0x0318
#define R_BD_DESA_VIQ    0x0320
#define R_BD_DESA_BEQ    0x0328
#define R_BD_DESA_BKQ    0x0330
#define R_BD_DESA_HI0Q   0x0340
#define R_BD_DESA_MPDU   0x0338
#define R_BD_WORK_BCN    0x0383
#define R_BD_NUM_MGMT    0x0380
#define R_BD_NUM_MPDU    0x0382
#define R_BD_NUM_VOQ     0x0384
#define R_BD_NUM_VIQ     0x0386
#define R_BD_NUM_BEQ     0x0388
#define R_BD_NUM_BKQ     0x038A
#define R_BD_NUM_HI0Q    0x038C
#define R_BD_RWPTR_CLR   0x039C
#define R_BD_IDX_VOQ     0x03A0
#define R_BD_IDX_VIQ     0x03A4
#define R_BD_IDX_BEQ     0x03A8
#define R_BD_IDX_BKQ     0x03AC
#define R_BD_IDX_MGMT    0x03B0
#define R_BD_IDX_MPDU    0x03B4
#define R_BD_IDX_HI0Q    0x03B8
#define R_BD_DESA_H2CQ   0x1320
#define R_BD_NUM_H2CQ    0x1328
#define R_BD_IDX_H2CQ    0x132C
#define B_BCNQ_GO        (1u << 4)

typedef struct {
	uint8_t*  desc;
	uint64_t  desc_phy;
	uint8_t*  pay;
	uint64_t  pay_phy;
	uint32_t  pay_slot;
	uint16_t  len;
	uint16_t  wp;
	uint16_t  rp;
	uint16_t  num_reg;
	uint16_t  idx_reg;
} txbd_q;

static txbd_q _q_bcn, _q_h2c, _q_mgmt, _q_hi0, _q_bk, _q_be, _q_vi, _q_vo;
static uint8_t* _rx_desc;
static uint64_t _rx_desc_phy;
static uint8_t* _rx_buf;
static uint64_t _rx_buf_phy;
static uint32_t _rx_rp;
static uint32_t _rx_tag;
static uint32_t _rx_c2h, _rx_data, _rx_err, _rx_tagerr, _rx_ovf;

static int _txq_alloc(txbd_q* q, uint16_t len, uint32_t pay_slot,
		uint16_t num_reg, uint16_t idx_reg) {
	ewokos_addr_t va;

	q->len = len;
	q->wp = q->rp = 0;
	q->pay_slot = pay_slot;
	q->num_reg = num_reg;
	q->idx_reg = idx_reg;

	va = dma_alloc(TXBD_ENT_SZ * (uint32_t)len);
	if (va == 0)
		return -1;
	memset((void*)(uintptr_t)va, 0, TXBD_ENT_SZ * (uint32_t)len);
	q->desc = (uint8_t*)(uintptr_t)va;
	q->desc_phy = (uint64_t)dma_phy_addr(va);

	/* packet descriptor plus body in one slot, so one buffer-descriptor
	 * pair can point at both without a second mapping */
	va = dma_alloc(pay_slot * (uint32_t)len);
	if (va == 0)
		return -1;
	q->pay = (uint8_t*)(uintptr_t)va;
	q->pay_phy = (uint64_t)dma_phy_addr(va);

	if (q->desc_phy == 0 || q->pay_phy == 0 ||
			(q->desc_phy | q->pay_phy) >> 32) {
		klog("orin wifi: ring not DMA32 (desc=%llx pay=%llx)\n",
				(unsigned long long)q->desc_phy,
				(unsigned long long)q->pay_phy);
		return -1;
	}
	return 0;
}

static int _rings_alloc(void) {
	if (_rx_desc != NULL)
		return 0;
	if (_txq_alloc(&_q_bcn, 1, TXPKT_DESC_SZ + 4096, 0, 0) != 0 ||
			_txq_alloc(&_q_h2c, 16, TXPKT_DESC_SZ + 512,
					R_BD_NUM_H2CQ, R_BD_IDX_H2CQ) != 0 ||
			_txq_alloc(&_q_mgmt, 16, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_MGMT, R_BD_IDX_MGMT) != 0 ||
			_txq_alloc(&_q_hi0, 8, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_HI0Q, R_BD_IDX_HI0Q) != 0 ||
			_txq_alloc(&_q_bk, 64, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_BKQ, R_BD_IDX_BKQ) != 0 ||
			_txq_alloc(&_q_be, 64, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_BEQ, R_BD_IDX_BEQ) != 0 ||
			_txq_alloc(&_q_vi, 64, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_VIQ, R_BD_IDX_VIQ) != 0 ||
			_txq_alloc(&_q_vo, 64, TXPKT_DESC_SZ + 2048,
					R_BD_NUM_VOQ, R_BD_IDX_VOQ) != 0)
		return -1;

	ewokos_addr_t va = dma_alloc(RXBD_ENT_SZ * RX_RING_N);
	if (va == 0)
		return -1;
	memset((void*)(uintptr_t)va, 0, RXBD_ENT_SZ * RX_RING_N);
	_rx_desc = (uint8_t*)(uintptr_t)va;
	_rx_desc_phy = (uint64_t)dma_phy_addr(va);

	va = dma_alloc(RX_BUF_SZ * RX_RING_N);
	if (va == 0)
		return -1;
	_rx_buf = (uint8_t*)(uintptr_t)va;
	_rx_buf_phy = (uint64_t)dma_phy_addr(va);
	if (_rx_desc_phy == 0 || _rx_buf_phy == 0 ||
			(_rx_desc_phy | _rx_buf_phy) >> 32)
		return -1;

	_rx_rp = 0;
	_rx_tag = 0;
	return 0;
}

static void _rx_arm(uint32_t i) {
	volatile uint8_t* bd = _rx_desc + i * RXBD_ENT_SZ;
	((volatile uint16_t*)bd)[0] = (uint16_t)RX_BUF_SZ;
	((volatile uint16_t*)bd)[1] = 0;
	((volatile uint32_t*)bd)[1] = (uint32_t)(_rx_buf_phy +
			(uint64_t)i * RX_BUF_SZ);
}

static void _rx_fill(void) {
	uint32_t i;
	for (i = 0; i < RX_RING_N; i++)
		_rx_arm(i);
	__asm__ volatile("dsb sy" ::: "memory");
	bsp_wifi_ww(R_BD_IDX_MPDU, 0);
}

/* rtw_pci_reset_buf_desc() + rtw_pci_dma_reset(): hand every ring to the MAC
 * and clear both directions of the read/write pointers. */
static void _pci_setup(void) {
	txbd_q* qs[] = { &_q_bcn, &_q_h2c, &_q_mgmt, &_q_hi0,
			&_q_bk, &_q_be, &_q_vi, &_q_vo };
	uint8_t t;

	t = bsp_wifi_rb(R_PCI_CTRL + 3);
	bsp_wifi_wb(R_PCI_CTRL + 3, (uint8_t)(t | 0xf7));

	bsp_wifi_wl(R_BD_DESA_BCN, (uint32_t)_q_bcn.desc_phy);
	bsp_wifi_wl(R_BD_DESA_H2CQ, (uint32_t)_q_h2c.desc_phy);
	bsp_wifi_ww(R_BD_NUM_H2CQ, (uint16_t)(_q_h2c.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_MGMT, (uint32_t)_q_mgmt.desc_phy);
	bsp_wifi_ww(R_BD_NUM_MGMT, (uint16_t)(_q_mgmt.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_BKQ, (uint32_t)_q_bk.desc_phy);
	bsp_wifi_ww(R_BD_NUM_BKQ, (uint16_t)(_q_bk.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_BEQ, (uint32_t)_q_be.desc_phy);
	bsp_wifi_ww(R_BD_NUM_BEQ, (uint16_t)(_q_be.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_VOQ, (uint32_t)_q_vo.desc_phy);
	bsp_wifi_ww(R_BD_NUM_VOQ, (uint16_t)(_q_vo.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_VIQ, (uint32_t)_q_vi.desc_phy);
	bsp_wifi_ww(R_BD_NUM_VIQ, (uint16_t)(_q_vi.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_HI0Q, (uint32_t)_q_hi0.desc_phy);
	bsp_wifi_ww(R_BD_NUM_HI0Q, (uint16_t)(_q_hi0.len & TRX_BD_IDX_MASK));
	bsp_wifi_wl(R_BD_DESA_MPDU, (uint32_t)_rx_desc_phy);
	bsp_wifi_ww(R_BD_NUM_MPDU, (uint16_t)(RX_RING_N & TRX_BD_IDX_MASK));

	for (unsigned i = 0; i < sizeof(qs) / sizeof(qs[0]); i++) {
		qs[i]->wp = 0;
		qs[i]->rp = 0;
	}
	_rx_rp = 0;
	_rx_tag = 0;
	_rx_fill();

	bsp_wifi_wl(R_BD_RWPTR_CLR, 0xffffffffu);
	bsp_wifi_wl_set(R_TXBD_H2CQ_CSR, B_CLR_H2CQ_HOST | B_CLR_H2CQ_HW);
	bsp_wifi_wl_set(R_PCI_CTRL, B_RST_TRXDMA_INTF | B_RX_TAG_EN);
}

/* rtw_tx_fill_tx_desc(): the 48-byte descriptor in front of every frame.
 * qsel picks the hardware queue, rate_id/rate come from the rate-control
 * table the caller selected (management frames use the lowest basic rate). */
#define QSEL_MGMT   18u
#define QSEL_H2C    19u
#define QSEL_BEACON 16u
#define RATEID_B_20M 8u
#define RATEID_G      7u
#define DESC_RATE1M   0u
#define DESC_RATE6M   4u

static uint8_t _tx_sn;

static void _txdesc_build(uint8_t* d, uint32_t len, uint8_t qsel, uint8_t rate_id,
		uint8_t rate, int bmc, uint8_t sec_type, int report) {
	uint32_t* w = (uint32_t*)d;

	memset(d, 0, TXPKT_DESC_SZ);
	/* SW sequence numbering: hwseq and dis_qselseq stay clear so the
	 * header's own sequence number is used */
	w[0] = (len & 0xffffu) | (TXPKT_DESC_SZ << 16) |
			(bmc ? (1u << 24) : 0) | (1u << 26);
	w[1] = ((uint32_t)qsel << 8) | ((uint32_t)rate_id << 16) |
			(((uint32_t)sec_type & 0x3u) << 22);
	w[3] = (1u << 8) | (1u << 10);           /* use_rate, no fallback */
	w[4] = rate & 0x7fu;
	if (report) {
		/* SPE_RPT (w2 bit19) asks the firmware for a C2H TX report
		 * carrying this sn, so the host can see a frame was sent */
		_tx_sn = (uint8_t)(_tx_sn + 1u);
		w[2] = 1u << 19;
		w[6] = ((uint32_t)_tx_sn << 2) & 0x7cu;
	}
}

/* Publish one packet into a TX queue's slot and advance the write index.
 * own marks the beacon queue's reserved-page semantics (bit15 of psb_len). */
static int _txq_kick(txbd_q* q, const uint8_t* body, uint32_t size, int own,
		int doorbell, uint8_t qsel, uint8_t rate_id, uint8_t rate, int bmc,
		uint8_t sec_type, int report) {
	uint32_t slot;
	uint64_t dma;
	volatile uint8_t* bd;
	uint32_t psb;

	if (q == NULL || q->desc == NULL || size + TXPKT_DESC_SZ > q->pay_slot)
		return -1;
	slot = q->wp % q->len;
	dma = q->pay_phy + (uint64_t)slot * q->pay_slot;

	memcpy(q->pay + (uintptr_t)slot * q->pay_slot + TXPKT_DESC_SZ, body, size);
	_txdesc_build(q->pay + (uintptr_t)slot * q->pay_slot, size, qsel, rate_id,
			rate, bmc, sec_type, report);

	bd = q->desc + slot * TXBD_ENT_SZ;
	psb = (TXPKT_DESC_SZ + size - 1u) / 128u + 1u;
	if (own)
		psb |= 1u << 15;
	((volatile uint16_t*)bd)[0] = (uint16_t)TXPKT_DESC_SZ;
	((volatile uint16_t*)bd)[1] = (uint16_t)psb;
	((volatile uint32_t*)bd)[1] = (uint32_t)dma;
	((volatile uint16_t*)(bd + 8))[0] = (uint16_t)size;
	((volatile uint16_t*)(bd + 8))[1] = 0;
	((volatile uint32_t*)(bd + 8))[1] = (uint32_t)(dma + TXPKT_DESC_SZ);
	__asm__ volatile("dsb sy" ::: "memory");

	q->wp = (uint16_t)((slot + 1u) % q->len);
	if (doorbell && q->idx_reg != 0)
		bsp_wifi_ww(q->idx_reg, (uint16_t)(q->wp & TRX_BD_IDX_MASK));
	return (int)slot;
}

/* Drain the MPDU ring.  The payload follows the 24-byte RX descriptor plus the
 * driver-info blob and the alignment shift the MAC reports. */
uint32_t bsp_wifi_rx_poll(bsp_wifi_rx_cb cb, void* ctx, uint32_t budget) {
	uint32_t done = 0;
	uint32_t hw;

	if (_rx_desc == NULL)
		return 0;
	hw = (bsp_wifi_rl(R_BD_IDX_MPDU) >> 16) & TRX_BD_IDX_MASK;
	while (_rx_rp != hw && done < budget) {
		uint32_t i = _rx_rp;
		volatile uint8_t* bd = _rx_desc + i * RXBD_ENT_SZ;
		const uint8_t* buf = _rx_buf + (uintptr_t)i * RX_BUF_SZ;
		uint32_t w0 = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
				((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
		uint32_t w2 = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) |
				((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
		uint32_t len = w0 & 0x3fffu;
		/* the DRV_INFO_SIZE nibble counts 8-byte units (rx.c: "drv_info_sz
		 * is in unit of 8-bytes"), the shift is already bytes */
		uint32_t drv = ((w0 >> 16) & 0xfu) * 8u;
		uint32_t shift = (w0 >> 24) & 3u;
		uint32_t off = RX_PKT_DESC_SZ + drv + shift;
		int c2h = (w2 & (1u << 28)) != 0;
		uint16_t tag = ((volatile uint16_t*)bd)[1];

		if (tag != (uint16_t)_rx_tag)
			_rx_tagerr++;
		_rx_tag = (_rx_tag + 1u) % 8192u;

		/* the descriptor's length field is the frame body only (rtw88
		 * sizes its skb as pkt_len + pkt_offset), so the body is
		 * buf+off with length pkt_len, not pkt_len - off. */
		if (len + off <= RX_BUF_SZ) {
			/* PHY status page: page 0 (CCK/legacy) reports A/B power
			 * in word0[15:8] / word1[7:0], page 1 in word0[23:8];
			 * rtw88 subtracts 110 to get dBm (gain correction needs
			 * the CCK GI bounds, which this stage does not track). */
			const uint8_t* phy = buf + RX_PKT_DESC_SZ;
			int8_t rssi = -100;
			int8_t pa = (int8_t)phy[1], pb;
			if ((phy[0] & 0xf) == 0) {
				pb = (int8_t)phy[4];
				rssi = (int8_t)((pa > pb ? pa : pb) - 110);
			} else if ((phy[0] & 0xf) == 1) {
				pb = (int8_t)phy[2];
				rssi = (int8_t)((pa > pb ? pa : pb) - 110);
			}
			if (c2h)
				_rx_c2h++;
			else
				_rx_data++;
			if (cb != NULL)
				cb(ctx, buf + off, len, c2h, rssi);
		} else {
			_rx_err++;
		}

		_rx_arm(i);
		__asm__ volatile("dsb sy" ::: "memory");
		_rx_rp = (i + 1u) % RX_RING_N;
		done++;
		if (_rx_rp == hw)
			hw = (bsp_wifi_rl(R_BD_IDX_MPDU) >> 16) & TRX_BD_IDX_MASK;
	}
	if (done != 0)
		bsp_wifi_ww(R_BD_IDX_MPDU, (uint16_t)(_rx_rp & TRX_BD_IDX_MASK));
	if (done >= budget)
		_rx_ovf++;
	return done;
}

void bsp_wifi_rx_stats(uint32_t* c2h, uint32_t* data, uint32_t* err,
		uint32_t* tagerr, uint32_t* pending) {
	uint32_t hw = _rx_desc == NULL ? 0 :
			(bsp_wifi_rl(R_BD_IDX_MPDU) >> 16) & TRX_BD_IDX_MASK;
	if (c2h != NULL)
		*c2h = _rx_c2h;
	if (data != NULL)
		*data = _rx_data;
	if (err != NULL)
		*err = _rx_err;
	if (tagerr != NULL)
		*tagerr = _rx_tagerr;
	if (pending != NULL)
		*pending = (hw + RX_RING_N - _rx_rp) % RX_RING_N;
}

/* ------------------------------------------------------------------ */
/*  MAC initialisation: FIFO split, H2C queue, 8822C WMAC setup        */
/* ------------------------------------------------------------------ */

/*
 * After the firmware is running the MAC still has no TX/RX path: the host has
 * to hand it the transmit-FIFO partition (how many 128-byte pages each priority
 * queue may take, and where the reserved pages start), the H2C ring bounds, and
 * the whole WMAC/EDCA/RX-filter register set.  This is rtw_mac_init() +
 * rtw8822c_mac_init(); it is what turns REG_CR's TX/RX DMA and MAC-enable bits
 * on, so receiving anything depends on it.
 */

#define R_H2C_HEAD         0x0244
#define R_H2C_TAIL         0x0248
#define R_H2C_READ_ADDR    0x024C
#define R_H2C_INFO         0x0254
#define R_H2C_PKT_WP       0x10D4
#define R_H2C_PKT_RP       0x10D0
#define R_BSSID            0x00A0
#define R_TRXFF_BNDY       0x0114
#define R_RXFF_BNDY        0x011C
#define R_AUTO_LLT_V1      0x0208
#define R_TXDMA_OFFSET_CHK 0x020C
#define R_BCNQ_BDNY_V1     0x0424
#define R_BCNQ1_BDNY_V1    0x0456
#define R_INFO_1           0x0230
#define R_INFO_2           0x0234
#define R_INFO_3           0x0238
#define R_INFO_4           0x023C
#define R_INFO_5           0x0240
#define B_LD_RQPN2         (1u << 31)
#define B_AUTO_INIT_LLT    (1u << 0)
#define B_EN_WR_FREE_TAIL  (1u << 4)     /* BIT(20) of REG_FWHW_TXQ_CTRL */
#define B_APP_PHYSTS       (1u << 28)
#define B_RXDMA_ARBBW_EN   (1u << 0)
#define TXFF_PAGES         (262144u / 128u)
#define RXFF_SIZE          24576u
#define C2H_PKT_BUF        256u
#define PAGE_SIZE_SHIFT    7

/* page_table_8822c[1] (hq, nq, lq, exq, gapq) and rqpn_table_8822c[1]
 * (vo, vi, be, bk, mg, hi) for the PCIe interface */
#define PG_HQ 64
#define PG_NQ 64
#define PG_LQ 64
#define PG_EXQ 64
#define PG_GAPQ 1
#define DM_NORMAL 2
#define DM_LOW 1
#define DM_EXTRA 0
#define DM_HIGH 3

#define BIT_TXDMA_MAP(v, shift) ((((v) & 3u) << (shift)))

static uint16_t _rsvd_boundary;

static void _txdma_queue_mapping(void) {
	uint16_t map;

	bsp_wifi_wb(R_TXDMA_PQ_MAP + 1, (uint8_t)(3u << 6));  /* HIQ -> high */
	map = (uint16_t)(BIT_TXDMA_MAP(DM_HIGH, 14) |
			BIT_TXDMA_MAP(DM_EXTRA, 12) |
			BIT_TXDMA_MAP(DM_LOW, 10) |
			BIT_TXDMA_MAP(DM_LOW, 8) |
			BIT_TXDMA_MAP(DM_NORMAL, 6) |
			BIT_TXDMA_MAP(DM_NORMAL, 4));
	bsp_wifi_ww(R_TXDMA_PQ_MAP, map);

	bsp_wifi_wb(R_CR, 0);
	bsp_wifi_wb(R_CR, (uint8_t)(B_HCI_TXDMA_EN | B_HCI_RXDMA_EN |
			B_TXDMA_EN | B_RXDMA_EN | B_PROTOCOL_EN |
			B_SCHEDULE_EN | B_MACTXEN | B_MACRXEN));
	bsp_wifi_wl(R_TXBD_H2CQ_CSR, B_H2CQ_FULL);
}

/* rtw_sec_enable_sec_engine(): REG_CR.SEC_ENGINE_EN + REG_SEC_CONFIG */
static void _sec_enable(void) {
	/* ww_mask/wl_mask shift val by the mask's low bit, so pass it unshifted */
	bsp_wifi_ww_mask(R_CR, 1u << 9, 1u);
	bsp_wifi_wl(0x0680, bsp_wifi_rl(0x0680) | 0xcfu);
}

static int _prio_queue_cfg(void) {
	uint16_t pubq;
	uint32_t tries;

	/* rtw_set_trx_fifo_info(): driver reserved pages + the H2C buffers */
	_rsvd_boundary = (uint16_t)(TXFF_PAGES - (16u + 24u + 8u + 8u + 0u + 4u + 50u));
	pubq = (uint16_t)(_rsvd_boundary - PG_HQ - PG_LQ - PG_NQ - PG_EXQ - PG_GAPQ);

	bsp_wifi_ww(R_INFO_1, PG_HQ);
	bsp_wifi_ww(R_INFO_2, PG_LQ);
	bsp_wifi_ww(R_INFO_3, PG_NQ);
	bsp_wifi_ww(R_INFO_4, PG_EXQ);
	bsp_wifi_ww(R_INFO_5, pubq);
	bsp_wifi_wl_set(R_RQPN_CTRL_2, B_LD_RQPN2);

	bsp_wifi_ww(R_FIFOPAGE_CTRL_2, _rsvd_boundary);
	bsp_wifi_wb_set(R_FWHW_TXQ_CTRL + 2, (uint8_t)(B_EN_WR_FREE_TAIL));
	bsp_wifi_ww(R_BCNQ_BDNY_V1, _rsvd_boundary);
	bsp_wifi_ww(R_FIFOPAGE_CTRL_2 + 2, _rsvd_boundary);
	bsp_wifi_ww(R_BCNQ1_BDNY_V1, _rsvd_boundary);
	bsp_wifi_wl(R_RXFF_BNDY, RXFF_SIZE - C2H_PKT_BUF - 1u);

	bsp_wifi_wb_set(R_AUTO_LLT_V1, (uint8_t)B_AUTO_INIT_LLT);
	for (tries = 0; tries < 20000u; tries++) {
		if ((bsp_wifi_rb(R_AUTO_LLT_V1) & B_AUTO_INIT_LLT) == 0)
			break;
		_udelay(50);
	}
	if (tries >= 20000u) {
		klog("orin wifi: auto-LLT init never completed\n");
		return -1;
	}
	bsp_wifi_wb(R_CR + 3, 0);
	return 0;
}

static int _init_h2c(void) {
	uint32_t h2cq_addr, h2cq_size, wp, rp;
	uint8_t v;

	h2cq_addr = (TXFF_PAGES - 50u - 4u - 0u - 8u) << PAGE_SIZE_SHIFT;
	h2cq_size = 8u << PAGE_SIZE_SHIFT;

	bsp_wifi_wl(R_H2C_HEAD, (bsp_wifi_rl(R_H2C_HEAD) & 0xfffc0000u) | h2cq_addr);
	bsp_wifi_wl(R_H2C_READ_ADDR,
			(bsp_wifi_rl(R_H2C_READ_ADDR) & 0xfffc0000u) | h2cq_addr);
	bsp_wifi_wl(R_H2C_TAIL,
			(bsp_wifi_rl(R_H2C_TAIL) & 0xfffc0000u) | (h2cq_addr + h2cq_size));

	v = bsp_wifi_rb(R_H2C_INFO);
	bsp_wifi_wb(R_H2C_INFO, (uint8_t)((v & 0xfc) | 0x01));
	v = bsp_wifi_rb(R_H2C_INFO);
	bsp_wifi_wb(R_H2C_INFO, (uint8_t)((v & 0xfb) | 0x04));

	v = bsp_wifi_rb(R_TXDMA_OFFSET_CHK + 1);
	bsp_wifi_wb(R_TXDMA_OFFSET_CHK + 1, (uint8_t)((v & 0x7f) | 0x80));

	wp = bsp_wifi_rl(R_H2C_PKT_WP) & M_DDMA_DLEN;
	rp = bsp_wifi_rl(R_H2C_PKT_RP) & M_DDMA_DLEN;
	if (h2cq_size != (wp >= rp ? h2cq_size - (wp - rp) : rp - wp)) {
		klog("orin wifi: H2C queue mismatch (wp=%u rp=%u size=%u)\n",
				wp, rp, h2cq_size);
		return -1;
	}
	return 0;
}

/* rtw8822c_mac_init(): protocol, EDCA, clock, beacon and RX-filter setup.
 * Every value is taken from rtw8822c.c's own scope — the file redefines many
 * WLAN_* constants that mac.h also carries with different values (PIFS, the
 * SIFS TRX fields, the aggregation limits, PRE_TXCNT_TIME_TH and RXFLTMAP1 all
 * differ), so picking them up from mac.h silently changes the MAC. */
static void _8822c_mac_init(void) {
	uint8_t v8;
	uint16_t v16;
	uint32_t v32;

	/* tx queue control */
	v8 = bsp_wifi_rb(R_FWHW_TXQ_CTRL);
	bsp_wifi_wb(R_FWHW_TXQ_CTRL, (uint8_t)(v8 | (0x80u & ~0x2u & ~0x4u)));
	bsp_wifi_wb(R_FWHW_TXQ_CTRL + 1, 0x1F);        /* WLAN_TXQ_RPT_EN */

	/* SIFS */
	bsp_wifi_ww(0x0428, (uint16_t)(0x0A | (0x10 << 8)));   /* SPEC_SIFS */
	bsp_wifi_wl(0x0514, (uint32_t)0x0A | (0x0Eu << 8) | (0x0Au << 16) | (0x10u << 24));
	bsp_wifi_ww(0x063C, (uint16_t)(0x0A | (0x0A << 8)));
	bsp_wifi_ww(0x063E, (uint16_t)(0x0E | (0x0E << 8)));

	/* data/rts rate fallback tables */
	bsp_wifi_wl(0x0430, 0x01000000u);
	bsp_wifi_wl(0x0434, 0x08070504u);
	bsp_wifi_wl(0x043C, 0x08070504u);
	bsp_wifi_wl(0x0444, 0xFE01F010u);
	bsp_wifi_wl(0x0448, 0x40000000u);
	bsp_wifi_wl(0x044C, 0x003FF010u);
	bsp_wifi_wl(0x0450, 0x40000000u);
	bsp_wifi_wl(0x049C, 0x0600F010u);
	bsp_wifi_wl(0x04A0, 0x000003E0u);
	bsp_wifi_wl(0x04A4, 0x0600F015u);
	bsp_wifi_wl(0x04A8, 0x000000E0u);

	/* protocol */
	bsp_wifi_wb(0x0455, 0x70);                       /* AMPDU max time */
	bsp_wifi_wb_set(0x045E, 0x04);                   /* EN_EOF */
	bsp_wifi_wb(0x04E5, (uint8_t)(0x1E0 & 0xff));
	bsp_wifi_wb(0x04E5 + 1, (uint8_t)((0x1E0 >> 8) | 0x08));
	bsp_wifi_wl(0x04C8, (uint32_t)0xFF | (0x08u << 8) | (0x3fu << 16) | (0x3fu << 24));
	bsp_wifi_ww(0x04CC + 2, (uint16_t)(0x01 | (0x08 << 8)));
	/* all four fast-EDCA thresholds are 0x06 (rtw8822c.c) */
	bsp_wifi_wb(0x1448, 0x06);
	bsp_wifi_wb(0x1448 + 2, 0x06);
	bsp_wifi_wb(0x144C, 0x06);
	bsp_wifi_wb(0x144C + 2, 0x06);
	bsp_wifi_wb_clr(0x0426, 0x20);                   /* close the BA parser */
	bsp_wifi_wl_clr(0x0440, 0x00600000u);            /* RRSR RSC bits */

	/* EDCA */
	bsp_wifi_wl(0x0500, 0x002FA226u);
	bsp_wifi_wl(0x0504, 0x005EA328u);
	bsp_wifi_wl(0x0508, 0x005EA42Bu);
	bsp_wifi_wl(0x050C, 0x0000A44Fu);
	bsp_wifi_wb(0x0512, 0x1C);                       /* PIFS */
	bsp_wifi_wb_clr(0x0520 + 1, 0x10);               /* SIFS_BK_EN >> 8 */
	bsp_wifi_wb_set(0x0524 + 1, 0x07);               /* TXOP|LSIG|STBC CFE */

	/* MAC clock: 80 MHz default on this part */
	bsp_wifi_wl_clr(0x0024, 0x00300000u);
	bsp_wifi_wb(0x055C, 80);
	bsp_wifi_wb(0x0638, 80);
	bsp_wifi_wb_set(0x0577, 0x0Eu);                  /* FREE_CNT | DIS_SECOND_CCA */
	bsp_wifi_wb_clr(0x05B4, 0x70);
	bsp_wifi_ww(0x0522, 0);                          /* TXPAUSE off */
	bsp_wifi_wb(0x051B, 0x09);                       /* slot time */
	bsp_wifi_wl(0x0544, (uint32_t)0x05 | (0x1Bu << 16));
	bsp_wifi_ww(0x055E, (uint16_t)0x30 | (0x30 << 8));
	bsp_wifi_wb_set(0x0550, 0x08);                   /* enable beacon function */
	bsp_wifi_wl(0x0540, (uint32_t)0x04 | (0x64u << 8));
	bsp_wifi_wb(0x0558, 0x04);
	bsp_wifi_wb(0x0551, 0x10);
	bsp_wifi_wb(0x0559, 0x02);
	bsp_wifi_wb(0x055D, 0xFF);

	/* WMAC */
	bsp_wifi_wl(0x0620, 0xFFFFFFFFu);
	bsp_wifi_wl(0x0620 + 4, 0xFFFFFFFFu);
	bsp_wifi_wb(0x06DC + 2, 0x84);                   /* response TX rate */
	bsp_wifi_wb(0x0640, 0x21);
	bsp_wifi_wb(0x0639, 0x6A);
	bsp_wifi_ww(0x0642, 0x40);
	bsp_wifi_wb(0x0650 + 2, 0xC8);
	bsp_wifi_wb(0x066C + 2, 0x05);                   /* BAR ACK type */
	bsp_wifi_ww(0x06A0, 0xFFFF);                     /* RXFLTMAP0 */
	bsp_wifi_ww(0x06A2, 0xFFFF);                     /* RXFLTMAP1 */
	bsp_wifi_ww(0x06A4, 0xFFFF);                     /* RXFLTMAP2 */
	bsp_wifi_wl(0x0608, 0xE400220Eu);                /* RCR */
	bsp_wifi_wb(0x060C, 12288u >> 9);                /* RX pkt limit 512B units */
	bsp_wifi_wb(0x0604 + 2, 0x30);
	bsp_wifi_wb(0x0604 + 1, 0x30);
	bsp_wifi_wl_set(0x1664, 0x200);
	bsp_wifi_wl(0x07D0 + 8, 0xb0810041u);
	bsp_wifi_wb(0x07D4, 0x98);

	/* RX power saving / error thresholds */
	v16 = (uint16_t)(bsp_wifi_rw(0x1610 + 2) & 0xF00Fu);
	v16 |= (uint16_t)(((1u << 26) | (1u << 24) | (1u << 22) | (1u << 20)) >> 16);
	bsp_wifi_ww(0x1610 + 2, v16);
	v16 = (uint16_t)(((1u & 0x7u) << 13) | 0x1000u | 0x0800u | 0x0400u |
			0x0200u | 0x0100u | 0x0080u);
	bsp_wifi_ww(0x1610, v16);
	bsp_wifi_wl(0x1614, 0xFFFFFFFFu);
	v16 = bsp_wifi_rw(0x1610);
	v16 &= (uint16_t)~(0x0020u | 0x0040u | 0x0010u);
	v16 = (uint16_t)((v16 & ~0x7u) | (0x07 & 0x7u));
	bsp_wifi_ww(0x1610, v16);
	bsp_wifi_wb_set(0x0718, 0x40);

	/* interrupt moderation */
	bsp_wifi_wl(0x0304, 0x33330000u);
	(void)v32;
}

static void _drv_info_cfg(void) {
	uint8_t v;

	bsp_wifi_wb(0x060F, 4);                          /* PHY_STATUS_SIZE */
	v = bsp_wifi_rb(R_TRXFF_BNDY + 1);
	bsp_wifi_wb(R_TRXFF_BNDY + 1, (uint8_t)((v & 0xf0u) | 0x0fu));
	bsp_wifi_wl_set(0x0608, B_APP_PHYSTS);
	bsp_wifi_wl_clr(0x07D0 + 4, 0x300u);
}

int bsp_wifi_mac_init(void) {
	if (_bar == 0)
		return -1;
	if (_rings_alloc() != 0) {
		klog("orin wifi: ring allocation failed\n");
		return -1;
	}
	_pci_setup();
	_txdma_queue_mapping();
	_sec_enable();
	if (_prio_queue_cfg() != 0)
		return -1;
	if (_init_h2c() != 0)
		return -1;
	_8822c_mac_init();
	_drv_info_cfg();
	/* rtw_pci_interface_cfg(): from cut D the PDN aux clock must follow the
	 * fast clock or the link drops during power transitions */
	if (_dev.cut_version >= 3)
		bsp_wifi_wl_mask(0x03FC, 1u << 26, 1u);
	_dev.mac_ready = 1;
	klog("orin wifi: MAC init done (cr=%02x boundary=%u free=%u)\n",
			bsp_wifi_rb(R_CR), _rsvd_boundary,
			bsp_wifi_rw(R_INFO_1));
	return 0;
}

/* ------------------------------------------------------------------ */
/*  H2C command queue                                                   */
/* ------------------------------------------------------------------ */

/*
 * Commands to the CPU are ordinary TX packets on the H2C queue: a 48-byte TX
 * descriptor followed by a 32-byte H2C frame.  The hardware advances
 * REG_H2C_PKT_READADDR as the firmware consumes them, so the write/read pair is
 * a confirmation channel that needs no radio — the cheapest way to prove the
 * transmit path and that the image is actually servicing host work.
 */
#define H2C_PKT_SIZE     32u
#define H2C_PKT_HDR_SIZE 8u
#define H2C_CATEGORY     0x01u
#define H2C_CMD_ID       0xFFu
#define H2C_SUB_GENERAL  0x0Du
#define H2C_SUB_PHYDM    0x11u
#define H2C_SUB_IQK      0x0Eu

static uint16_t _h2c_seq;

static int _h2c_send(uint16_t sub_id, uint32_t w2, uint16_t payload_len) {
	uint8_t pkt[H2C_PKT_SIZE];
	uint32_t* w = (uint32_t*)pkt;
	uint32_t tries;
	uint32_t wp, rp;

	memset(pkt, 0, sizeof(pkt));
	w[0] = (H2C_CATEGORY & 0x7fu) | ((uint32_t)H2C_CMD_ID << 8) |
			((uint32_t)sub_id << 16);
	w[1] = (uint32_t)(H2C_PKT_HDR_SIZE + payload_len) |
			((uint32_t)_h2c_seq << 16);
	w[2] = w2;
	_h2c_seq++;

	if (_txq_kick(&_q_h2c, pkt, sizeof(pkt), 0, 1, QSEL_H2C, 0, 0, 0, 0, 0) < 0)
		return -1;

	/* wait for the firmware to drain it */
	for (tries = 0; tries < 20000u; tries++) {
		wp = bsp_wifi_rl(R_H2C_PKT_WP) & M_DDMA_DLEN;
		rp = bsp_wifi_rl(R_H2C_PKT_RP) & M_DDMA_DLEN;
		if (wp == rp)
			return 0;
		_udelay(50);
	}
	klog("orin wifi: H2C sub=%02x not consumed (wp=%x rp=%x)\n", sub_id, wp, rp);
	return -1;
}

int bsp_wifi_send_h2c_info(void) {
	/* general info tells the CPU where its own TX boundary is;
	 * fw_tx_boundary = rsvd_fw_txbuf_addr - rsvd_boundary, in pages */
	uint32_t boundary = (TXFF_PAGES - 50u - 4u) - _rsvd_boundary;
	int rc;

	if (!_dev.mac_ready)
		return -1;
	uint32_t fw_rf_type = _dev.rf_path_num >= 2 ? 2u : 4u;  /* 2T2R : 1T1R */
	uint32_t ant = _dev.rf_path_num >= 2 ? 3u : 1u;        /* AB : A */

	rc = _h2c_send(H2C_SUB_GENERAL, (boundary & 0xffu) << 16, 4);
	if (rc != 0)
		return rc;
	/* phydm info: rfe/ref type, rf type, cut and antenna hints for the fw */
	return _h2c_send(H2C_SUB_PHYDM,
			((uint32_t)_dev.rfe_option & 0xffu) |
			((fw_rf_type & 0xffu) << 8) |
			(((uint32_t)_dev.cut_version & 0xffu) << 16) |
			((ant & 0xfu) << 24) | ((ant & 0xfu) << 28), 4);
}

/*
 * rtw8822c_do_iqk(): ask the firmware to run the RX IQ calibration and wait for
 * its report byte.  The calibration itself lives in the image; the host only
 * sends the H2C request and polls REG_RPT_CIP for the "done" marker.
 */
#define R_RPT_CIP   0x2d9c
#define R_IQKSTAT   0x1b10
#define IQK_DONE    0xaa

int bsp_wifi_do_iqk(void) {
	uint8_t chk = 0;
	uint32_t tries;

	if (_bar == 0 || !_dev.mac_ready)
		return -1;
	/* clear = 1, segment_iqk = 0 */
	if (_h2c_send(H2C_SUB_IQK, 1u, 1) != 0)
		return -1;
	for (tries = 0; tries < 100u; tries++) {
		chk = bsp_wifi_rb(R_RPT_CIP);
		if (chk == IQK_DONE)
			break;
		usleep(10000);
	}
	bsp_wifi_wb(R_IQKSTAT, 0);
	if (chk != IQK_DONE) {
		klog("orin wifi: IQK not done (rpt_cip=%02x)\n", chk);
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/*  C2HEVT mailbox: ask the running firmware for the hardware caps    */
/* ------------------------------------------------------------------ */

/*
 * REG_C2HEVT is the simplest host<->CPU channel: write a request id, the
 * firmware answers with a report id in the same register and parks the payload
 * right after it.  rtw88 uses it during probe (rtw_dump_hw_feature) to learn
 * the capability bits the vendor stored in the "HW feature" efuse region, which
 * is not in the map the host can read directly.  Working here means the
 * downloaded image is really running and servicing host requests, and it needs
 * no DMA rings.
 */
#define R_C2HEVT              0x01A0
#define C2H_HW_FEATURE_DUMP   0xfd
#define C2H_HW_FEATURE_REPORT 0x19
#define HW_FEATURE_LEN        13

/*
 * The request must be pending in REG_C2HEVT when the CPU comes out of reset:
 * rtw88 writes it in rtw_chip_efuse_enable() right after the MAC power-on and
 * only downloads the image afterwards, so the firmware sees the trigger during
 * its own boot and leaves the report in the register.  Writing it after the
 * image is already running gets no answer (measured: the register keeps
 * reading back 0xfd), hence this split request/read pair.
 */
void bsp_wifi_hw_request(void) {
	if (_bar == 0)
		return;
	bsp_wifi_wb(R_C2HEVT, C2H_HW_FEATURE_DUMP);
}

int bsp_wifi_hw_features(bsp_wifi_hwcap_t* out) {
	uint8_t feat[HW_FEATURE_LEN];
	bsp_wifi_hwcap_t cap;
	uint32_t w;
	uint32_t tries;
	int i;

	if (_bar == 0 || !_dev.fw_loaded)
		return -1;

	for (tries = 0; tries < 100u; tries++) {
		if (bsp_wifi_rb(R_C2HEVT) == C2H_HW_FEATURE_REPORT)
			break;
		usleep(10000);
	}
	if (bsp_wifi_rb(R_C2HEVT) != C2H_HW_FEATURE_REPORT) {
		klog("orin wifi: no hw feature report (c2hevt=%02x)\n",
				bsp_wifi_rb(R_C2HEVT));
		return -1;
	}
	for (i = 0; i < HW_FEATURE_LEN; i++)
		feat[i] = bsp_wifi_rb(R_C2HEVT + 2 + i);
	bsp_wifi_wb(R_C2HEVT, 0);

	/* every field lives in the dword at feat[4] (efuse.h GET_EFUSE_HW_CAP_*) */
	w = (uint32_t)feat[4] | ((uint32_t)feat[5] << 8) |
			((uint32_t)feat[6] << 16) | ((uint32_t)feat[7] << 24);
	cap.hci = (uint8_t)(w & 0xf);
	cap.bw = (uint8_t)((w >> 16) & 7);
	cap.nss = (uint8_t)((w >> 19) & 3);
	cap.ant_num = (uint8_t)((w >> 21) & 7);
	cap.ptcl = (uint8_t)((w >> 26) & 3);
	_dev.hw = cap;
	_dev.hw_ok = 1;
	if (out != NULL)
		*out = cap;
	klog("orin wifi: hw cap hci=%02x bw=%02x ptcl=%02x ant=%u nss=%u\n",
			cap.hci, cap.bw, cap.ptcl, cap.ant_num, cap.nss);
	return 0;
}

/* ------------------------------------------------------------------ */
/*  PHY tables: BB / AGC / RF radio / RFK init                          */
/* ------------------------------------------------------------------ */

/*
 * The 8822C needs several thousand baseband, AGC and RF register writes before
 * the radio can receive: rtw88 keeps them in conditional tables whose branches
 * select chip cut / interface / RFE option.  That selection is fixed for a
 * given board, so tools/gen_rtw8822c_tables.py evaluates the same state machine
 * offline and emits only the rows that reach hardware; the driver below just
 * walks flat (addr, data) lists.
 *
 * RF registers are not in the BAR2 aperture: each path has a 256-entry window
 * at 0x3c00 (A) / 0x4c00 (B), except RF address 0 (the mode register), which is
 * only writable through the SIPI 3-wire bridge at 0x1808 / 0x4108.
 */

struct rtw_reg_pair {
	uint32_t addr;
	uint32_t data;
};

#include "rtw8822c_tables.h"

#define RF_PATH_A_BASE     0x3c00u
#define RF_PATH_B_BASE     0x4c00u
#define RF_SIPI_A          0x1808u
#define RF_SIPI_B          0x4108u
#define RFREG_MASK         0x000fffffu
#define R_RF_CTRL          0x001F
#define R_DIS_DPD          0x0a70
#define R_ANAPAR_XTAL_0    0x1040
#define R_3WIRE            0x180c
#define R_3WIRE2           0x410c
#define R_ENCCK            0x1c3c
#define B_3WIRE_TX_EN      (1u << 0)
#define B_3WIRE_RX_EN      (1u << 1)
#define B_3WIRE_PI_ON      (1u << 28)
#define B_CCK_OFDM_BLK_EN  (3u << 0)

static const uint32_t _rf_base[2] = { RF_PATH_A_BASE, RF_PATH_B_BASE };
static const uint32_t _rf_sipi[2] = { RF_SIPI_A, RF_SIPI_B };

uint32_t bsp_wifi_read_rf(uint8_t path, uint32_t addr, uint32_t mask) {
	uint32_t dir = _rf_base[path & 1] + ((addr & 0xff) << 2);

	mask &= RFREG_MASK;
	return bsp_wifi_rl(dir) & mask;
}

/* rtw_phy_write_rf_reg_mix(): address 0 goes through SIPI, the rest directly. */
void bsp_wifi_write_rf(uint8_t path, uint32_t addr, uint32_t mask, uint32_t data) {
	uint32_t dir;

	path &= 1;
	addr &= 0xff;
	mask &= RFREG_MASK;
	if (addr == 0) {
		bsp_wifi_wl(_rf_sipi[path], ((addr << 20) | (data & RFREG_MASK)) &
				0x0fffffffu);
		_udelay(13);
		return;
	}
	dir = _rf_base[path] + (addr << 2);
	bsp_wifi_wl(dir, (bsp_wifi_rl(dir) & ~mask) | ((data << lowbit(mask)) & mask));
	_udelay(1);
}

static void _cfg_bb(const struct rtw_reg_pair* t, uint32_t n) {
	uint32_t i;

	for (i = 0; i < n; i++) {
		switch (t[i].addr) {
		case 0xfe: mdelay(50); break;
		case 0xfd: mdelay(5); break;
		case 0xfc: mdelay(1); break;
		case 0xfb: _udelay(55); break;
		case 0xfa: _udelay(5); break;
		case 0xf9: _udelay(1); break;
		default:   bsp_wifi_wl(t[i].addr, t[i].data); break;
		}
	}
}

static void _cfg_agc(const struct rtw_reg_pair* t, uint32_t n) {
	uint32_t i;

	for (i = 0; i < n; i++)
		bsp_wifi_wl(t[i].addr, t[i].data);
}

static void _cfg_rf(uint8_t path, const struct rtw_reg_pair* t, uint32_t n) {
	uint32_t i;

	for (i = 0; i < n; i++) {
		if (t[i].addr == 0xffe) {
			mdelay(50);
		} else if (t[i].addr == 0xfe) {
			_udelay(105);
		} else {
			bsp_wifi_write_rf(path, t[i].addr, RFREG_MASK, t[i].data);
		}
	}
}

/* rtw8822c_header_file_init(): open the 3-wire paths, optionally keeping the
 * CCK/OFDM blocks blocked while the tables load. */
static void _header_file_init(int pre) {
	bsp_wifi_wl_set(R_3WIRE, B_3WIRE_TX_EN | B_3WIRE_RX_EN);
	bsp_wifi_wl_set(R_3WIRE, B_3WIRE_PI_ON);
	bsp_wifi_wl_set(R_3WIRE2, B_3WIRE_TX_EN | B_3WIRE_RX_EN);
	bsp_wifi_wl_set(R_3WIRE2, B_3WIRE_PI_ON);
	if (pre)
		bsp_wifi_wl_clr(R_ENCCK, B_CCK_OFDM_BLK_EN);
	else
		bsp_wifi_wl_set(R_ENCCK, B_CCK_OFDM_BLK_EN);
}

/* rtw8822c_bb_reset(): toggle the BB reset bit in SYS_FUNC_EN */
static void _bb_reset(void) {
	bsp_wifi_ww_mask(R_SYS_FUNC_EN, (uint16_t)B_FEN_BB_RSTB,
			(uint16_t)B_FEN_BB_RSTB);
	bsp_wifi_ww_mask(R_SYS_FUNC_EN, (uint16_t)B_FEN_BB_RSTB, 0);
	bsp_wifi_ww_mask(R_SYS_FUNC_EN, (uint16_t)B_FEN_BB_RSTB,
			(uint16_t)B_FEN_BB_RSTB);
}

/* rtw8822c_toggle_igi(): pulse the RX IGI by two steps */
static void _toggle_igi(void) {
	uint32_t igi = bsp_wifi_rl(0x1d70) & 0x7fu;
	uint32_t low = igi >= 2u ? igi - 2u : 0u;

	bsp_wifi_wl_mask(0x1d70, 0x7fu, low);
	bsp_wifi_wl_mask(0x1d70, 0x7f00u, low);
	bsp_wifi_wl_mask(0x1d70, 0x7fu, igi);
	bsp_wifi_wl_mask(0x1d70, 0x7f00u, igi);
}

/* rtw8822c_config_trx_mode(): BB/RF transmit and receive path selection.
 * The BB/AGC/RF tables leave the TX IQ code (ORITXCODE), antenna map
 * (ANTMAP0), TX LG map (TXLGMAP) and CCK TX select (RXCCKSEL) at zero, so
 * this has to run after the table load or just nothing goes over the air. */
static void _config_trx_mode(int two_path) {
	int rx = two_path ? 3 : 1;               /* BB_PATH_AB : BB_PATH_A */

	bsp_wifi_wl_mask(0x1800, 0xfffffu, 0x33312u);   /* ORITXCODE  (A) */
	bsp_wifi_wl_mask(0x4100, 0xfffffu, two_path ? 0x33312u : 0x11111u);

	/* CCK RX path */
	if (two_path) {
		bsp_wifi_wl_mask(0x1a2c, 0x00600000u, 1u);
		bsp_wifi_wl_mask(0x1a2c, 0x00060000u, 1u);
		bsp_wifi_wl_mask(0x1a04, 0x0f000000u, 1u);
	} else {
		bsp_wifi_wl_mask(0x1a2c, 0x00600000u, 0u);
		bsp_wifi_wl_mask(0x1a2c, 0x00060000u, 0u);
		bsp_wifi_wl_mask(0x1a04, 0x0f000000u, 0u);
	}
	/* OFDM RX path */
	bsp_wifi_wl_mask(0x1d30, 0x300u, (uint32_t)(two_path ? 1 : 0));
	bsp_wifi_wl_mask(0x1d30, 0x600000u, (uint32_t)(two_path ? 1 : 0));
	bsp_wifi_wl_mask(0x0c44, 1u << 17, (uint32_t)(two_path ? 1 : 0));
	bsp_wifi_wl_mask(0x0c54, 1u << 20, (uint32_t)(two_path ? 1 : 0));
	bsp_wifi_wl_mask(0x0c38, 1u << 24, (uint32_t)(two_path ? 1 : 0));
	bsp_wifi_wl_mask(0x0824, 0x0f000000u, (uint32_t)rx);
	bsp_wifi_wl_mask(0x0824, 0x000f0000u, (uint32_t)rx);

	/* CCK TX path: tx_path_cck is always BB_PATH_A */
	bsp_wifi_wl_mask(0x1a04, 0xf0000000u, 8u);
	_bb_reset();
	/* OFDM TX path: 2T2R with 1ss-A selection uses ANTMAP0=0x31, LG=0x0400 */
	bsp_wifi_wl_mask(0x0820, 0xffu, (uint32_t)(two_path ? 0x31 : 0x11));
	bsp_wifi_wl_mask(0x1e2c, two_path ? 0xffffu : 0xffu,
			two_path ? 0x0400u : 0u);
	_bb_reset();
	_bb_reset();

	_toggle_igi();
}

/* rtw8822c_rf_init() trims (thermal, power trim, PA bias): values live in
 * the physical EFUSE and are folded into RF registers after the tables load.
 * Without them RF 0x60 (PA bias) keeps the table default of zero. */
static void _rf_trims(void) {
	static const uint16_t pabias_2g[2] = { 0x1d6, 0x1d5 };   /* A, B */
	static const uint16_t pabias_5g[2] = { 0x1d8, 0x1d7 };
	static const uint16_t therm_addr[2] = { 0x1ef, 0x1b0 };
	static const uint16_t pwr_2g[3] = { 0x1d4, 0x1ee, 0x1d2 };
	static const uint16_t pwr_5g[2][5] = {
		{ 0x1ec, 0x1e8, 0x1e4, 0x1e0, 0x1dc },
		{ 0x1eb, 0x1e7, 0x1e3, 0x1df, 0x1db },
	};
	static const uint8_t trim_idx[15] = {
		0, 1, 2, 2, 3, 4, 5, 6, 7, 3, 4, 5, 6, 7, 7
	};
	int8_t gain[2][8];
	int path, i, set = 0;
	uint8_t pg;

	/* thermal trim: RF 0x43 bits 19:16 (the low nibble is bit-reversed) */
	for (path = 0; path < _dev.rf_path_num; path++) {
		pg = _dev.efuse_phys[therm_addr[path]];
		if (pg == 0xff)
			break;
		bsp_wifi_write_rf((uint8_t)path, 0x43, 0xf0000u,
				((uint32_t)(pg >> 1) & 7u) |
				(((uint32_t)pg & 1u) << 3));
	}

	/* BB power trim: per channel-group gains from efuse */
	memset(gain, 0, sizeof(gain));
	for (i = 0; i < 3; i++) {
		pg = _dev.efuse_phys[pwr_2g[i]];
		if (pg == 0xff)
			continue;
		set = 1;
		gain[0][i] = (int8_t)(pg & 0x0fu);
		gain[1][i] = (int8_t)((pg >> 4) & 0x0fu);
	}
	for (i = 0; i < 5; i++) {
		for (path = 0; path < _dev.rf_path_num; path++) {
			pg = _dev.efuse_phys[pwr_5g[path & 1][i]];
			if (pg == 0xff)
				continue;
			set = 1;
			gain[path & 1][i + 3] = (int8_t)(pg & 0x1fu);
		}
	}
	if (set) {
		for (path = 0; path < _dev.rf_path_num; path++) {
			bsp_wifi_write_rf((uint8_t)path, 0xee, 1u << 19, 1);
			for (i = 0; i < 15; i++) {
				bsp_wifi_write_rf((uint8_t)path, 0x33,
						RFREG_MASK, (uint32_t)i);
				bsp_wifi_write_rf((uint8_t)path, 0x3f,
						RFREG_MASK,
						(uint32_t)(uint8_t)gain[path & 1][trim_idx[i]]);
			}
			bsp_wifi_write_rf((uint8_t)path, 0xee, 1u << 19, 0);
		}
	}

	/* PA bias: RF 0x60 bits 15:12 (2G) and 19:16 (5G) */
	for (path = 0; path < _dev.rf_path_num; path++) {
		pg = _dev.efuse_phys[pabias_2g[path]];
		if (pg == 0xff)
			return;
		bsp_wifi_write_rf((uint8_t)path, 0x60, 0xf000u, (uint32_t)pg & 0x0fu);
	}
	for (path = 0; path < _dev.rf_path_num; path++) {
		pg = _dev.efuse_phys[pabias_5g[path]];
		bsp_wifi_write_rf((uint8_t)path, 0x60, 0xf0000u, (uint32_t)pg & 0x0fu);
	}
}

/* --- rtw_coex (WLAN-only) init, 8822C ---------------------------------- */

#define R_LTECOEX_CTRL   0x1700
#define R_LTECOEX_WDATA  0x1704
#define R_LTECOEX_RDATA  0x1708
#define B_LTECOEX_READY  (1u << 29)

static void _ltecoex_wr(uint16_t off, uint32_t val) {
	uint32_t i;
	for (i = 0; i < 4000u && !(bsp_wifi_rl(R_LTECOEX_CTRL) & B_LTECOEX_READY); i++)
		_udelay(50);
	bsp_wifi_wl(R_LTECOEX_WDATA, val);
	bsp_wifi_wl(R_LTECOEX_CTRL, 0xc00f0000u | off);
}

static uint32_t _ltecoex_rd(uint16_t off) {
	uint32_t i;
	for (i = 0; i < 4000u && !(bsp_wifi_rl(R_LTECOEX_CTRL) & B_LTECOEX_READY); i++)
		_udelay(50);
	bsp_wifi_wl(R_LTECOEX_CTRL, 0x800f0000u | off);
	return bsp_wifi_rl(R_LTECOEX_RDATA);
}

static void _ltecoex_mask(uint16_t off, uint32_t mask, uint32_t val) {
	uint32_t tmp = _ltecoex_rd(off);
	tmp = (tmp & ~mask) | ((val << lowbit(mask)) & mask);
	_ltecoex_wr(off, tmp);
}

/* rtw_coex_power_on_setting() + rtw_coex_init_hw_config(wifi_only=true):
 * the WL-only antenna path, PTA setup and GNT workaround that the vendor
 * driver always applies after the PHY is up.  Without it the 8822C leaves
 * the BT/WL coexistence block in its reset state (RF path B mode option,
 * GNT masking, coex tables). */
static void _coex_init(void) {
	int share_ant = (_dev.bt_setting & 1u) != 0;
	uint8_t kt_ver = (uint8_t)((bsp_wifi_rb(0x00f1) >> 4) & 0xf);
	uint8_t v;

	/* rtw8822c_coex_cfg_init() */
	bsp_wifi_wb(0x0790, (uint8_t)((bsp_wifi_rb(0x0790) & ~0x3fu) | 0x5u));
	bsp_wifi_wb(0x0778, 0x1);
	bsp_wifi_wl_set(0x0040, (1u << 5) | (1u << 9));
	bsp_wifi_wb_set(0x04c6, 1u << 4);
	bsp_wifi_wb_clr(0x04c6, 1u << 5);
	bsp_wifi_ww_mask(0x0762, (uint16_t)(1u << 12), 1u);
	bsp_wifi_wb(0x04fc, (uint8_t)(bsp_wifi_rb(0x04fc) & ~0x3u));
	bsp_wifi_write_rf(1, 0x01, RFREG_MASK, 0x40000u);

	/* rtw_coex_coex_ctrl_owner(true): WL owns the antenna switch path */
	bsp_wifi_wb_set(0x0073, 1u << 2);

	/* rtw8822c_coex_cfg_rfe_type(): LTE coex off, plain TRX ctrl */
	_ltecoex_mask(0x38, 1u << 7, 0);
	_ltecoex_mask(0xa0, 0xffffu, 0xffffu);
	_ltecoex_mask(0xa4, 0xffffu, 0xffffu);

	/* COEX_SET_ANT_WONLY: GNT_BT -> SW low, GNT_WL -> SW high */
	_ltecoex_mask(0x38, 0xc000u, 1);
	_ltecoex_mask(0x38, 0x0c00u, 1);
	_ltecoex_mask(0x38, 0x3000u, 3);
	_ltecoex_mask(0x38, 0x0300u, 3);

	/* rtw_coex_table(force, 1): only the shared-antenna table exists */
	if (share_ant) {
		bsp_wifi_wl(0x06c0, 0x55555555u);
		bsp_wifi_wl(0x06c4, 0x55555555u);
		bsp_wifi_wl(0x06c8, 0xf0ffffffu);
	}

	/* rtw8822c_coex_cfg_gnt_fix() */
	bsp_wifi_wl_mask(0x1c30, 1u << 22, 1u);
	v = bsp_wifi_rb(0x1c39);
	bsp_wifi_wb(0x1c39, (uint8_t)(v & ~(1u << 4)));
	v = bsp_wifi_rb(0x1c3b);
	bsp_wifi_wb(0x1c3b, (uint8_t)(v | (1u << 4)));
	bsp_wifi_wb_set(0x4160, 1u << 3);
	if (share_ant) {
		bsp_wifi_wb_clr(0x1860, 1u << 3);
		if (kt_ver >= 3)
			bsp_wifi_wb_clr(0x1ca7, 1u << 3);
	} else {
		if (kt_ver >= 3) {
			bsp_wifi_wb_clr(0x1860, 1u << 3);
			bsp_wifi_wb_set(0x1ca7, 1u << 3);
		} else {
			bsp_wifi_wb_set(0x1860, 1u << 3);
		}
	}
}

int bsp_wifi_phy_init(void) {
	uint8_t xcap;

	if (_bar == 0)
		return -1;

	/* power up the BB/RF domains */
	bsp_wifi_wb_set(R_SYS_FUNC_EN, (uint8_t)(B_FEN_BB_GLB_RST | B_FEN_BB_RSTB));
	bsp_wifi_wb_set(R_RF_CTRL, (uint8_t)(B_RF_EN | B_RF_RSTB | B_RF_SDM_RSTB));
	bsp_wifi_wl_set(R_WLRF1, B_WLRF1_BBRF_EN);

	/* disable low-rate DPD */
	bsp_wifi_wl(R_DIS_DPD, (bsp_wifi_rl(R_DIS_DPD) & ~0x3ffu) | 0x3ffu);

	_header_file_init(1);
	_cfg_bb(bb_tbl, BB_TBL_LEN);
	_cfg_agc(agc_tbl, AGC_TBL_LEN);

	/* rtw_load_rfk_table() preamble, then the MP-cal BB rows */
	bsp_wifi_wl_mask(0x1e24, 1u << 17, 1);
	bsp_wifi_wl_mask(0x1cd0, 1u << 28, 1);
	bsp_wifi_wl_mask(0x1cd0, 1u << 29, 1);
	bsp_wifi_wl_mask(0x1cd0, 1u << 30, 1);
	bsp_wifi_wl_mask(0x1cd0, 1u << 31, 0);
	_cfg_bb(rfk_init_tbl, RFK_INIT_TBL_LEN);

	_cfg_rf(0, rf_a_tbl, RF_A_TBL_LEN);
	_cfg_rf(1, rf_b_tbl, RF_B_TBL_LEN);

	/* TX power reference: the BB table leaves the OFDM reference field at
	 * 0 (only the CCK one is preset), which mutes OFDM/HT/VHT output.
	 * Program both paths the way rtw8822c_set_write_tx_power_ref() does. */
	{
		static const uint32_t txref_cck[2] = { 0x18a0, 0x41a0 };
		static const uint32_t txref_ofdm[2] = { 0x18e8, 0x41e8 };
		uint32_t cck = (bsp_wifi_rl(0x18a0) >> 16) & 0x7f;
		if (cck == 0)
			cck = 0x51;
		for (int p = 0; p < 2; p++) {
			bsp_wifi_wl_mask(0x1c90, 1u << 15, 0);
			bsp_wifi_wl_mask(txref_cck[p], 0x7f0000u, cck);
		}
		for (int p = 0; p < 2; p++) {
			bsp_wifi_wl_mask(0x1c90, 1u << 15, 0);
			bsp_wifi_wl_mask(txref_ofdm[p], 0x1fc00u, cck);
		}
	}

	xcap = _dev.crystal_cap & 0x7f;
	bsp_wifi_wl(R_ANAPAR_XTAL_0,
			(bsp_wifi_rl(R_ANAPAR_XTAL_0) & 0xfffc03u) |
			((uint32_t)xcap << 2) | ((uint32_t)xcap << 9));
	_header_file_init(0);
	_config_trx_mode(_dev.rf_path_num >= 2);
	_rf_trims();
	_coex_init();

	_dev.phy_ready = 1;
	klog("orin wifi: PHY tables loaded (bb=%u agc=%u rfk=%u rfA=%u rfB=%u "
			"xcap=%u)\n", BB_TBL_LEN, AGC_TBL_LEN, RFK_INIT_TBL_LEN,
			RF_A_TBL_LEN, RF_B_TBL_LEN, xcap);
	klog("orin wifi: rf A00=%06x A03=%06x bb850=%08x ori=%08x ant=%08x\n",
			bsp_wifi_read_rf(0, 0x00, RFREG_MASK),
			bsp_wifi_read_rf(0, 0x03, RFREG_MASK),
			bsp_wifi_rl(0x0850), bsp_wifi_rl(0x1800), bsp_wifi_rl(0x0820));
	klog("orin wifi: rf60=%06x/%06x rf43=%06x/%06x\n",
			bsp_wifi_read_rf(0, 0x60, RFREG_MASK),
			bsp_wifi_read_rf(1, 0x60, RFREG_MASK),
			bsp_wifi_read_rf(0, 0x43, RFREG_MASK),
			bsp_wifi_read_rf(1, 0x43, RFREG_MASK));
	return 0;
}

/* ------------------------------------------------------------------ */
/*  Channel selection (2.4 GHz) + LC calibration                        */
/* ------------------------------------------------------------------ */

/*
 * Selecting a channel touches three layers: the baseband filters and AGC
 * (bb), the MAC's bandwidth/rate-fallback registers (mac), and the RF
 * synthesizer through the LUT/3-wire interface (rf).  rtw88 does all three in
 * rtw8822c_set_channel(); the 2 GHz branch is what scanning 2.4G beacons needs,
 * and the 5 GHz branch is left out until the band is actually exercised.
 *
 * After a channel change the synthesizer must be re-locked (do_lck).  On this
 * part that is a plain sequence of RF writes with a poll, not a firmware
 * request, so it works before any H2C capability exists.
 */

#define R_AFE_CTRL1      0x0024
#define R_USTIME_TSF     0x055c
#define R_USTIME_EDCA    0x0638
#define R_BGCTRL         0x1a14
#define B_RX_IQ_WEIGHT   (3u << 8)
#define R_TXF0           0x1a20
#define R_TXF1           0x1a24
#define R_TXF2           0x1a28
#define R_TXF3           0x1a98
#define R_TXF4           0x1a9c
#define R_TXF5           0x1aa0
#define R_TXF6           0x1aac
#define R_TXF7           0x1ab0
#define R_SCOTRK         0x0c30
#define R_TXDFIR0        0x0808
#define R_CCKTXONLY      0x1a80
#define B_BB_CCK_CHECK_EN (1u << 18)
#define R_CCAMSK         0x1c80
#define R_RXAGCCTL0      0x18ac
#define R_RXAGCCTL       0x41ac
#define B_RXAGC_CCK      (0xfu << 12)
#define B_RXAGC_OFDM     (0x1fu << 4)
#define R_CCK_CHECK      0x0454
#define B_CHECK_CCK_EN   (1u << 7)
#define R_DATA_SC        0x0483
#define R_WMAC_TRXPTCL   0x0668
#define B_RFMOD          (3u << 7)
#define B_RFMOD_40M      (1u << 7)
#define B_RFMOD_80M      (1u << 8)
#define B_MAC_CLK_SEL    (3u << 20)
#define R_DFIRBW         0x0810
#define R_SBD            0x088c
#define B_SUBTUNE        (0xfu << 12)
#define R_TXBWCTL        0x09b0
#define R_TXCLK          0x09b4
#define R_PT_CHSMO       0x0cbc
#define B_PT_OPT         (1u << 21)
#define R_CCKSB          0x1a00
#define R_CCK_SOURCE     0x1abc
#define B_NBI_EN         (1u << 30)
#define R_RF_SYN_PFD     0xb0
#define R_RF_SYN_CTRL    0xbb
#define R_RF_AAC_CTRL    0xca
#define R_RF_FAST_LCK    0xcc
#define R_RF_CFGCH       0x18
#define R_RF_LUTWA       0x33
#define R_RF_LUTWD0      0x3f
#define R_RF_LUTWE2      0xee
#define R_RSTB           0x1c90
#define B_RSTB_3WIRE     (1u << 8)
#define R_ANAPAR_A       0x1830
#define R_ANAPAR_B       0x4130
#define B_ANAPAR_UPDATE  (1u << 29)

static void _rstb_3wire(int enable) {
	if (enable) {
		bsp_wifi_wl_mask(R_RSTB, B_RSTB_3WIRE, 1);
		bsp_wifi_wl_mask(R_ANAPAR_A, B_ANAPAR_UPDATE, 1);
		bsp_wifi_wl_mask(R_ANAPAR_B, B_ANAPAR_UPDATE, 1);
	} else {
		bsp_wifi_wl_mask(R_RSTB, B_RSTB_3WIRE, 0);
	}
}

static void _bb_2g(uint8_t ch, uint8_t bw) {
	bsp_wifi_wl_clr(R_BGCTRL, B_RX_IQ_WEIGHT);
	bsp_wifi_wl_set(R_TXF4, 1u << 20);
	bsp_wifi_wl_clr(R_CCK_CHECK, B_CHECK_CCK_EN);
	bsp_wifi_wl_clr(R_CCKTXONLY, B_BB_CCK_CHECK_EN);
	bsp_wifi_wl_mask(R_CCAMSK, 0x3f000000u, 0xf);

	/* AGC CCK/OFDM thresholds depend on the occupied bandwidth */
	if (bw == 1) {                       /* 40 MHz */
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_CCK, 4);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_CCK, 4);
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_OFDM, 0);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_OFDM, 0);
	} else {
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_CCK, 5);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_CCK, 5);
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_OFDM, 6);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_OFDM, 6);
	}

	if (ch == 13 || ch == 14)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x969);
	else if (ch == 11 || ch == 12)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x96a);
	else
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x9aa);

	/* channel 14 (Japan) uses a different TX filter set */
	if (ch == 14) {
		bsp_wifi_wl_mask(R_TXF0, 0xffff0000u, 0x3da0);
		bsp_wifi_wl(R_TXF1, 0x4962c931u);
		bsp_wifi_wl_mask(R_TXF2, 0xffff, 0x6aa3);
		bsp_wifi_wl_mask(R_TXF3, 0xffff0000u, 0xaa7b);
		bsp_wifi_wl_mask(R_TXF4, 0xffff, 0xf3d7);
		bsp_wifi_wl(R_TXF5, 0);
		bsp_wifi_wl(R_TXF6, 0xff012455u);
		bsp_wifi_wl(R_TXF7, 0xffff);
	} else {
		bsp_wifi_wl_mask(R_TXF0, 0xffff0000u, 0x5284);
		bsp_wifi_wl(R_TXF1, 0x3e18fec8u);
		bsp_wifi_wl_mask(R_TXF2, 0xffff, 0x0a88);
		bsp_wifi_wl_mask(R_TXF3, 0xffff0000u, 0xacc4);
		bsp_wifi_wl_mask(R_TXF4, 0xffff, 0xc8b2);
		bsp_wifi_wl(R_TXF5, 0x00faf0deu);
		bsp_wifi_wl(R_TXF6, 0x00122344u);
		bsp_wifi_wl(R_TXF7, 0x0fffffffu);
	}
	bsp_wifi_wl_mask(R_TXDFIR0, 0x70, ch == 13 ? 3 : 1);
}

static int _is_5g(uint8_t ch) {
	return ch >= 36 && ch <= 177;
}

/* rtw8822c_set_channel_bb() 5 GHz branch */
static void _bb_5g(uint8_t ch) {
	bsp_wifi_wl_set(R_CCKTXONLY, B_BB_CCK_CHECK_EN);
	bsp_wifi_wl_set(R_CCK_CHECK, B_CHECK_CCK_EN);
	bsp_wifi_wl_set(R_BGCTRL, B_RX_IQ_WEIGHT);
	bsp_wifi_wl_clr(R_TXF4, 1u << 20);
	bsp_wifi_wl_mask(R_CCAMSK, 0x3f000000u, 0x22);
	bsp_wifi_wl_mask(R_TXDFIR0, 0x70, 3);

	/* OFDM AGC threshold per 5 GHz sub-band */
	if (ch <= 64) {                          /* UNII-1 / UNII-2A */
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_OFDM, 1);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_OFDM, 1);
	} else if (ch <= 144) {                  /* UNII-2C */
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_OFDM, 2);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_OFDM, 2);
	} else {                                 /* UNII-3 */
		bsp_wifi_wl_mask(R_RXAGCCTL0, B_RXAGC_OFDM, 3);
		bsp_wifi_wl_mask(R_RXAGCCTL, B_RXAGC_OFDM, 3);
	}

	if (ch >= 36 && ch <= 51)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x494);
	else if (ch >= 52 && ch <= 55)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x493);
	else if (ch >= 56 && ch <= 111)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x453);
	else if (ch >= 112 && ch <= 119)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x452);
	else if (ch >= 120 && ch <= 172)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x412);
	else if (ch >= 173 && ch <= 177)
		bsp_wifi_wl_mask(R_SCOTRK, 0xfff, 0x411);
}

/* bandwidth part shared by both bands (rtw8822c_set_channel_bb tail) */
static void _bb_bw(uint8_t bw) {
	switch (bw) {
	case 1:                                  /* 40 MHz */
		bsp_wifi_wl_mask(R_CCKSB, 1u << 4, 0);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xf, 0x5);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xc0, 0x0);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xff00, 0);
		bsp_wifi_wl_mask(R_CCK_SOURCE, B_NBI_EN, 1);
		bsp_wifi_wl_mask(R_SBD, B_SUBTUNE, 0x1);
		bsp_wifi_wl_mask(R_PT_CHSMO, B_PT_OPT, 1);
		break;
	case 2:                                  /* 80 MHz */
		bsp_wifi_wl_mask(R_TXBWCTL, 0xf, 0xa);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xc0, 0x0);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xff00, 0);
		bsp_wifi_wl_mask(R_SBD, B_SUBTUNE, 0x6);
		bsp_wifi_wl_mask(R_PT_CHSMO, B_PT_OPT, 1);
		break;
	default:                                 /* 20 MHz */
		bsp_wifi_wl_mask(R_DFIRBW, 0x3ff0, 0x19b);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xf, 0x0);
		bsp_wifi_wl_mask(R_TXBWCTL, 0xffc0, 0x0);
		bsp_wifi_wl_mask(R_TXCLK, 0x700, 0x7);
		bsp_wifi_wl_mask(R_TXCLK, 0x700000, 0x6);
		bsp_wifi_wl_mask(R_CCK_SOURCE, B_NBI_EN, 0);
		bsp_wifi_wl_mask(R_SBD, B_SUBTUNE, 0x1);
		bsp_wifi_wl_mask(R_PT_CHSMO, B_PT_OPT, 0);
		break;
	}
}

static void _mac_2g(uint8_t ch, uint8_t bw, uint8_t pci) {
	uint32_t v;

	bsp_wifi_wb(R_DATA_SC, (uint8_t)(((pci & 0xf) << 4) | (pci & 0xf)));

	v = bsp_wifi_rl(R_WMAC_TRXPTCL) & ~B_RFMOD;
	if (bw == 2)
		v |= B_RFMOD_80M;
	else if (bw == 1)
		v |= B_RFMOD_40M;
	bsp_wifi_wl(R_WMAC_TRXPTCL, v);

	/* this part always runs the MAC clock from the 80 MHz hardware default */
	v = bsp_wifi_rl(R_AFE_CTRL1) & ~B_MAC_CLK_SEL;
	bsp_wifi_wl(R_AFE_CTRL1, v);
	bsp_wifi_wb(R_USTIME_TSF, 80);
	bsp_wifi_wb(R_USTIME_EDCA, 80);

	/* CCK is a 2.4 GHz thing: the 5 GHz path keeps the check enabled */
	v = bsp_wifi_rb(R_CCK_CHECK);
	if (_is_5g(ch))
		bsp_wifi_wb(R_CCK_CHECK, (uint8_t)(v | B_CHECK_CCK_EN));
	else
		bsp_wifi_wb(R_CCK_CHECK, (uint8_t)(v & ~B_CHECK_CCK_EN));
}

static void _rf_2g(uint8_t ch, uint8_t bw) {
	uint32_t rf18, rxbb;
	uint8_t path;

	rf18 = bsp_wifi_read_rf(0, R_RF_CFGCH, RFREG_MASK);
	rf18 &= ~((3u << 8 | 1u << 16) | 0xffu | (3u << 17) | (3u << 12));
	rf18 |= ch & 0xff;
	if (_is_5g(ch)) {
		rf18 |= (1u << 16) | (1u << 8);           /* RF18_BAND_5G */
		if (ch >= 149)
			rf18 |= 1u << 18;                 /* RFSI > ch140 */
		else if (ch >= 100)
			rf18 |= 1u << 17;                 /* RFSI >= ch80 */
	}
	switch (bw) {
	case 1:  rf18 |= 1u << 13; rxbb = 0x10; break;         /* 40 MHz */
	case 2:  rf18 |= 1u << 12; rxbb = 0x08; break;         /* 80 MHz */
	default: rf18 |= 3u << 12; rxbb = 0x18; break;         /* 20 MHz */
	}

	_rstb_3wire(0);
	for (path = 0; path < 2; path++) {
		bsp_wifi_write_rf(path, R_RF_LUTWE2, 0x04, 1);
		bsp_wifi_write_rf(path, R_RF_LUTWA, 0x1f, 0x12);
		bsp_wifi_write_rf(path, R_RF_LUTWD0, RFREG_MASK, rxbb);
		bsp_wifi_write_rf(path, R_RF_LUTWE2, 0x04, 0);
		bsp_wifi_write_rf(path, R_RF_CFGCH, RFREG_MASK, rf18);
	}
	_rstb_3wire(1);
}

/* rtw8822c_do_lck(): re-lock the synthesizer, both paths */
static void _do_lck(void) {
	uint32_t val, tries;

	bsp_wifi_write_rf(0, R_RF_SYN_CTRL, RFREG_MASK, 0x80010);
	bsp_wifi_write_rf(0, R_RF_SYN_PFD, RFREG_MASK, 0x1f0fa);
	_udelay(1000);
	bsp_wifi_write_rf(0, R_RF_AAC_CTRL, RFREG_MASK, 0x80000);
	bsp_wifi_write_rf(0, R_RF_AAC_CTRL, RFREG_MASK, 0x80001);
	for (tries = 0; tries < 100u; tries++) {
		val = bsp_wifi_read_rf(0, R_RF_AAC_CTRL, 0x1000);
		if (val != 1)
			break;
		_udelay(1000);
	}
	bsp_wifi_write_rf(0, R_RF_SYN_PFD, RFREG_MASK, 0x1f0f8);
	bsp_wifi_write_rf(1, R_RF_SYN_CTRL, RFREG_MASK, 0x80010);

	bsp_wifi_write_rf(0, R_RF_FAST_LCK, RFREG_MASK, 0x0f000);
	bsp_wifi_write_rf(0, R_RF_FAST_LCK, RFREG_MASK, 0x4f000);
	_udelay(1000);
	bsp_wifi_write_rf(0, R_RF_FAST_LCK, RFREG_MASK, 0x0f000);
}

int bsp_wifi_set_channel(uint8_t channel, uint8_t bw) {
	int to5g, was5g;

	if (_bar == 0 || !_dev.phy_ready)
		return -1;
	to5g = _is_5g(channel);
	if (!to5g && (channel < 1 || channel > 14)) {
		klog("orin wifi: channel %u is not a 2.4/5 GHz channel\n", channel);
		return -1;
	}
	was5g = _is_5g(_dev.channel);

	if (to5g)
		_bb_5g(channel);
	else
		_bb_2g(channel, bw);
	_bb_bw(bw);
	_mac_2g(channel, bw, 0);
	_rf_2g(channel, bw);

	/* the synthesizer is re-locked and the RX IQ re-calibrated on the first
	 * tune and on band switches (rtw88's need_rfk path) */
	if (!_dev.channel || to5g != was5g) {
		_do_lck();
		/* IQK experiment disabled: the firmware accepts the request but
		 * never reports done, so check whether that blocks TX */
	}
	_dev.channel = channel;
	_dev.bandwidth = bw;
	klog("orin wifi: channel %u bw%u set (rf18=%06x bb850=%08x)\n",
			channel, bw, bsp_wifi_read_rf(0, R_RF_CFGCH, RFREG_MASK),
			bsp_wifi_rl(0x0850));
	return 0;
}

/* ------------------------------------------------------------------ */
/*  management TX (active scan)                                        */
/* ------------------------------------------------------------------ */

/*
 * Port 0's MAC address lives at 0x0610 (rtw_vif_port[0]); the management
 * queue ring is what a scan's probe request goes out on, with the lowest basic
 * rate and hardware sequence numbering.  Completion is the hardware read
 * pointer catching up with the write pointer in the queue's index register.
 */
#define R_PORT0_MAC   0x0610

int bsp_wifi_set_mac(const uint8_t mac[6]) {
	int i;

	if (_bar == 0)
		return -1;
	for (i = 0; i < 6; i++)
		bsp_wifi_wb(R_PORT0_MAC + (uint32_t)i, mac[i]);
	/* rtw_ops_add_interface(): STA port beacon ctrl = EN_BCN_FUNCTION only
	 * (clears the reset default EN_TXBCN_RPT | DIS_TSF_UDT bits) */
	bsp_wifi_wb(0x0550, 0x08);
	return 0;
}

int bsp_wifi_tx_mgmt(const uint8_t* frame, uint32_t len) {
	txbd_q* q = &_q_mgmt;
	uint8_t qsel = QSEL_MGMT;
	static uint16_t seq;
	uint8_t buf[512];
	uint32_t wp, hw, tries;
	int bmc;

	if (_bar == 0 || q->desc == NULL || frame == NULL)
		return -1;
	if (len < 24 || len > sizeof(buf) || len + TXPKT_DESC_SZ > q->pay_slot)
		return -1;
	memcpy(buf, frame, len);
	/* software sequence control: hwseq off, seq number in the header */
	buf[22] = (uint8_t)((seq & 0xf) << 4);
	buf[23] = (uint8_t)((seq >> 4) & 0xff);
	seq = (uint16_t)((seq + 1) & 0xfff);
	bmc = (buf[4] & 1) != 0;                /* addr1 multicast/broadcast */
	if (_txq_kick(q, buf, len, 0, 1, qsel, RATEID_B_20M, DESC_RATE1M,
				bmc, 0, 1) < 0)
		return -1;

	wp = q->wp & TRX_BD_IDX_MASK;
	for (tries = 0; tries < 200u; tries++) {
		hw = (bsp_wifi_rl(q->idx_reg) >> 16) & TRX_BD_IDX_MASK;
		if (hw == wp)
			return 0;
		_udelay(50);
	}
	klog("orin wifi: mgmt tx timeout (wp=%u hw=%u)\n", wp, hw);
	return -1;
}

/* --- security CAM (rtw_sec_write_cam) ---------------------------------- */
/*
 * 8 dwords per entry: [0] keyid|type|group|valid|addr[0..1], [1] addr[2..5],
 * [2..5] key bytes, [6..7] zero.  Entries 0..3 are the default/group keys
 * (indexed by the key id in the CCMP header); the single STA's pairwise key
 * lives in entry 4, the same slot rtw_sec_get_free_cam() picks.
 */
#define R_SEC_CMD_REG    0x0670
#define R_SEC_WRITE_REG  0x0674
#define CAM_KEY_TYPE_AES 4u

int bsp_wifi_install_key(int group, int keyidx, const uint8_t key[16],
		const uint8_t addr[6]) {
	uint32_t idx = group ? (uint32_t)(keyidx & 3) : 4u;
	uint32_t base = idx << 3;
	uint32_t w[8];
	int i;

	if (_bar == 0 || key == NULL || addr == NULL)
		return -1;
	memset(w, 0, sizeof(w));
	w[0] = ((uint32_t)keyidx & 3u) | (CAM_KEY_TYPE_AES << 2) |
			((uint32_t)(group ? 1 : 0) << 6) | (1u << 15) |
			((uint32_t)addr[0] << 16) | ((uint32_t)addr[1] << 24);
	w[1] = (uint32_t)addr[2] | ((uint32_t)addr[3] << 8) |
			((uint32_t)addr[4] << 16) | ((uint32_t)addr[5] << 24);
	for (i = 0; i < 4; i++)
		w[2 + i] = (uint32_t)key[i * 4] | ((uint32_t)key[i * 4 + 1] << 8) |
				((uint32_t)key[i * 4 + 2] << 16) |
				((uint32_t)key[i * 4 + 3] << 24);
	for (i = 7; i >= 0; i--) {
		bsp_wifi_wl(R_SEC_WRITE_REG, w[i]);
		bsp_wifi_wl(R_SEC_CMD_REG, 0x80010000u | (base + (uint32_t)i));
	}
	_udelay(20);
	klog("orin wifi: cam %s idx=%u keyidx=%u\n",
			group ? "group" : "pairwise", idx, keyidx & 3);
	return 0;
}

/* --- 802.11 data TX on the BE queue ------------------------------------ */

int bsp_wifi_tx_data_writable(void) {
	txbd_q* q = &_q_be;
	uint32_t next;

	if (_bar == 0 || q->desc == NULL)
		return 0;
	next = (q->wp + 1u) % q->len;
	return next != ((bsp_wifi_rl(q->idx_reg) >> 16) & TRX_BD_IDX_MASK);
}

int bsp_wifi_tx_data(const uint8_t* frame, uint32_t len, uint8_t sec_type) {
	txbd_q* q = &_q_be;
	uint8_t rate_id = _is_5g(_dev.channel) ? RATEID_G : RATEID_B_20M;

	if (_bar == 0 || q->desc == NULL || frame == NULL || len < 24)
		return -1;
	if (!bsp_wifi_tx_data_writable())
		return -1;
	return _txq_kick(q, frame, len, 0, 1, 0u, rate_id, DESC_RATE1M, 0,
			sec_type, 0) < 0 ? -1 : 0;
}

/* Diagnostic: RCR bit 0 (AAP) accepts every physical address, bypassing the
 * address match.  Off by default; used to tell "the AP did not answer" from
 * "the answer was filtered out". */
void bsp_wifi_set_promisc(int on) {
	if (_bar == 0)
		return;
	if (on)
		bsp_wifi_wl_set(0x0608, 1u << 0);
	else
		bsp_wifi_wl_clr(0x0608, 1u << 0);
}

/* Link state of port 0: BSSID (0x0618), AID (0x06a8[10:0]) and the net type
 * field in REG_CR[17:16] (0=no link, 2=managed linked). */
#define R_PORT0_BSSID  0x0618
#define R_PORT0_AID    0x06a8

int bsp_wifi_set_bssid(const uint8_t bssid[6]) {
	int i;

	if (_bar == 0)
		return -1;
	for (i = 0; i < 6; i++)
		bsp_wifi_wb(R_PORT0_BSSID + (uint32_t)i, bssid[i]);
	return 0;
}

int bsp_wifi_link(const uint8_t bssid[6], uint16_t aid, uint8_t net_type) {
	int i;

	if (_bar == 0)
		return -1;
	for (i = 0; i < 6; i++)
		bsp_wifi_wb(R_PORT0_BSSID + (uint32_t)i, bssid[i]);
	bsp_wifi_wl_mask(R_PORT0_AID, 0x7ffu, aid);
	bsp_wifi_wl_mask(R_CR, 0x30000u, net_type);
	_dev.linked = net_type != 0 ? 1 : 0;
	klog("orin wifi: link bssid=%02x:%02x:%02x:%02x:%02x:%02x aid=%u type=%u\n",
			bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
			aid, net_type);
	return 0;
}

/* ------------------------------------------------------------------ */
/*  report                                                            */
/* ------------------------------------------------------------------ */

bsp_wifi_t* bsp_wifi_dev(void) {
	return &_dev;
}

void bsp_wifi_report(char* buf, uint32_t size) {
	if (_bar == 0) {
		snprintf(buf, size, "not attached\n");
		return;
	}
	snprintf(buf, size,
			"pci: %04x:%04x @%02x:%02x.0 bar2=%llx/%x %s link=gen%u x%u\n"
			"chip: sys_cfg1=%08x cut=%c rf=%uT cr=%08x mcufw=%04x\n"
			"mac: %02x:%02x:%02x:%02x:%02x:%02x rfe=%u xcap=%u "
			"plan=%02x bt=%02x therm=%u/%u\n"
"fw: %s version %u.%u.%u feature=%08x\n"
			"hwcap: %s hci=%02x bw=%02x ptcl=%02x ant=%u nss=%u\n"
			"state: attached=1 powered=%d efuse=%d\n",
			_dev.vendor, _dev.device, _dev.bus, _dev.dev,
			(unsigned long long)_dev.bar_phys, _dev.bar_size,
			_dev.inherited ? "inherited" : "cold-owned",
			_dev.link_speed, _dev.link_width,
			_dev.sys_cfg1, (char)('A' + _dev.cut_version),
			_dev.rf_path_num, bsp_wifi_rl(R_CR), bsp_wifi_rw(R_MCUFW_CTRL),
			_dev.mac[0], _dev.mac[1], _dev.mac[2],
			_dev.mac[3], _dev.mac[4], _dev.mac[5],
			_dev.rfe_option, _dev.crystal_cap, _dev.channel_plan,
			_dev.bt_setting, _dev.thermal[0], _dev.thermal[1],
			_dev.fw_loaded ? "running" : "not loaded",
			_dev.fw_ver, _dev.fw_subver, _dev.fw_subindex, _dev.fw_feature,
			_dev.hw_ok ? "reported" : "not read",
			_dev.hw.hci, _dev.hw.bw, _dev.hw.ptcl,
			_dev.hw.ant_num, _dev.hw.nss,
			_dev.powered, _dev.efuse_loaded);
}
