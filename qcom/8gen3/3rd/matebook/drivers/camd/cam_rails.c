/* SPDX-License-Identifier: GPL-2.0-only */
#include "cam_rails.h"
#include "cam_hw.h"
#include <qcom8gen3_rpmh_tcs.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>
#include <string.h>
#include <ewoksys/klog.h>
#include <unistd.h>

#define CMD_DB_DATA_OFFSET 144U
#define CMD_DB_RSC_OFFSET 8U
#define CMD_DB_RSC_SIZE 16U
#define CMD_DB_ENTRY_SIZE 24U
#define CMD_DB_MAX_SLAVES 8U
#define CMD_DB_MAGIC 0x0c0330dbU

#define RSC_TCS_OFF QCOM8GEN3_RSC_TCS_OFFSET
#define TCS_STRIDE 672U
#define IRQ_ENABLE 0x00U
#define IRQ_STATUS 0x04U
#define IRQ_CLEAR 0x08U
#define AMC_ENABLE (1U << 16)
#define AMC_TRIGGER (1U << 24)
#define WRITE_RESP_MSGID 0x00010108U

static struct {
    uint32_t control, status, cmd_enable;
    uint32_t cmd_msgid, cmd_addr, cmd_data, cmd_status, cmd_stride;
} rsc = {
    .control = 0x14U,
    .status = 0x18U,
    .cmd_enable = 0x1cU,
    .cmd_msgid = 0x30U,
    .cmd_addr = 0x34U,
    .cmd_data = 0x38U,
    .cmd_status = 0x3cU,
    .cmd_stride = 20U,
};

static uint8_t cd8(uint32_t off) {
    return *(volatile uint8_t*)(uintptr_t)(CMDDB_VA + off);
}
static uint16_t cd16(uint32_t off) {
    volatile uint8_t* p = (volatile uint8_t*)(uintptr_t)(CMDDB_VA + off);
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t cd32(uint32_t off) {
    return cam_rd(CMDDB_VA, off);
}

static int cmd_db_id_matches(uint32_t entry, const char* id) {
    for (uint32_t i = 0; i < 8U; i++) {
        uint8_t expected = (uint8_t)id[i];
        if (cd8(entry + i) != expected)
            return 0;
        if (expected == 0)
            return 1;
    }
    return 1;
}

static int cmd_db_find(const char* name, uint32_t* addr, uint32_t* aux_off, uint32_t* aux_len) {
    if (cd32(4U) != CMD_DB_MAGIC)
        return -1;
    for (uint32_t i = 0; i < CMD_DB_MAX_SLAVES; i++) {
        uint32_t r = CMD_DB_RSC_OFFSET + i * CMD_DB_RSC_SIZE;
        if (cd16(r) == 0)
            break;
        uint32_t entries = CMD_DB_DATA_OFFSET + cd16(r + 2U);
        uint32_t data_off = cd16(r + 4U);
        uint32_t count = cd16(r + 6U);
        if (entries >= CMDDB_SIZE || count > (CMDDB_SIZE - entries) / CMD_DB_ENTRY_SIZE)
            return -1;
        for (uint32_t j = 0; j < count; j++) {
            uint32_t entry = entries + j * CMD_DB_ENTRY_SIZE;
            if (!cmd_db_id_matches(entry, name))
                continue;
            if (addr)
                *addr = cd32(entry + 16U);
            if (aux_off)
                *aux_off = CMD_DB_DATA_OFFSET + data_off + cd16(entry + 22U);
            if (aux_len)
                *aux_len = cd16(entry + 20U);
            return 0;
        }
    }
    return -1;
}

static void rsc_detect(void) {
    uint32_t id = cam_rd(RSC_VA, 0);
    if (((id >> 16) & 0xffU) >= 3) {
        rsc.control = 0x24U;
        rsc.status = 0x28U;
        rsc.cmd_enable = 0x2cU;
        rsc.cmd_msgid = 0x34U;
        rsc.cmd_addr = 0x38U;
        rsc.cmd_data = 0x3cU;
        rsc.cmd_status = 0x40U;
        rsc.cmd_stride = 24U;
    }
}

static uint32_t rpmh_reg(uint32_t reg) {
    return cam_rd(RSC_VA, RSC_TCS_OFF + reg);
}
static void rpmh_wr(uint32_t reg, uint32_t val) {
    cam_wr(RSC_VA, RSC_TCS_OFF + reg, val);
}
static uint32_t rpmh_cmd(uint32_t cmd, uint32_t reg) {
    return RSC_TCS_OFF + cmd * rsc.cmd_stride + reg;
}
static int rpmh_wr_sync(uint32_t reg, uint32_t val) {
    rpmh_wr(reg, val);
    for (unsigned i = 0; i < 100000; i++) {
        if (rpmh_reg(reg) == val)
            return 0;
        cam_delay_us(1);
    }
    return -1;
}

static uint32_t rpmh_read32(void* ctx, uint32_t off) {
    (void)ctx;
    return cam_rd(RSC_VA, off);
}
static void rpmh_relax(void* ctx) {
    (void)ctx;
    cam_delay_us(1);
}

static int rpmh_failed;
static uint32_t compl_without_irq;

static int rpmh_write_owned(uint32_t address, uint32_t data) {
    const uint32_t irq_bit = 1U;
    const qcom8gen3_rpmh_io_t io = {0, rpmh_read32, rpmh_relax};
    uint32_t control;

    if (rpmh_failed)
        return -1;
    control = rpmh_reg(rsc.control);
    if ((control & (AMC_ENABLE | AMC_TRIGGER)) || !(rpmh_reg(rsc.status) & 1U))
        goto fail;
    control &= ~AMC_TRIGGER;
    if (rpmh_wr_sync(rsc.control, control) != 0)
        goto fail;
    control &= ~AMC_ENABLE;
    if (rpmh_wr_sync(rsc.control, control) != 0)
        goto fail;
    if (rpmh_wr_sync(rsc.cmd_enable, 0) != 0)
        goto fail;

    cam_wr(RSC_VA, RSC_TCS_OFF + IRQ_CLEAR, irq_bit);
    for (unsigned i = 0; i < 100000; i++) {
        if (!(cam_rd(RSC_VA, RSC_TCS_OFF + IRQ_STATUS) & irq_bit))
            break;
        cam_delay_us(1);
    }
    cam_wr(RSC_VA, RSC_TCS_OFF + IRQ_ENABLE, cam_rd(RSC_VA, RSC_TCS_OFF + IRQ_ENABLE) | irq_bit);

    cam_wr(RSC_VA, rpmh_cmd(0, rsc.cmd_msgid), WRITE_RESP_MSGID);
    cam_wr(RSC_VA, rpmh_cmd(0, rsc.cmd_addr), address);
    cam_wr(RSC_VA, rpmh_cmd(0, rsc.cmd_data), data);
    if (rpmh_wr_sync(rsc.cmd_enable, 1U) != 0)
        goto fail;
    if (rpmh_wr_sync(rsc.control, AMC_ENABLE) != 0)
        goto fail;
    cam_wr(RSC_VA, RSC_TCS_OFF + rsc.control, AMC_ENABLE | AMC_TRIGGER);

    if (qcom8gen3_rpmh_wait_irq(&io, rpmh_cmd(0, rsc.cmd_status), irq_bit, 1000000,
                                &compl_without_irq) != 0)
        goto fail;

    if (rpmh_wr_sync(rsc.control, rpmh_reg(rsc.control) & ~AMC_TRIGGER) ||
        rpmh_wr_sync(rsc.control, 0) || rpmh_wr_sync(rsc.cmd_enable, 0))
        goto fail;
    cam_wr(RSC_VA, RSC_TCS_OFF + IRQ_CLEAR, irq_bit);
    for (unsigned i = 0; i < 100000; i++) {
        if (!(cam_rd(RSC_VA, RSC_TCS_OFF + IRQ_STATUS) & irq_bit) && (rpmh_reg(rsc.status) & 1U))
            return 0;
        cam_delay_us(1);
    }
    return -1;
fail:
    rpmh_failed = 1;
    slog("cam_rails: RPMh write addr=%x data=%x failed (ctrl=%x st=%x)\n", address, data,
         rpmh_reg(rsc.control), rpmh_reg(rsc.status));
    return -1;
}

static int rpmh_write(uint32_t address, uint32_t data) {
    if (rpmh_failed)
        return -1;
    /* The reference leases the shared apps-RSC TCS0 through its systemd
     * io-resource service.  ewokos has no such lease, so wait briefly for an
     * in-flight AMC (another direct RPMh user) and then refuse rather than
     * overwrite a live transaction, like adreno_rpmh.c. */
    for (unsigned i = 0; i < 100; i++) {
        if (!(rpmh_reg(rsc.control) & (AMC_ENABLE | AMC_TRIGGER)))
            break;
        usleep(1000);
    }
    if (rpmh_reg(rsc.control) & (AMC_ENABLE | AMC_TRIGGER)) {
        slog("cam_rails: RPMh TCS0 busy; vote skipped\n");
        return -1;
    }
    return rpmh_write_owned(address, data);
}

static int rpmh_supply(const char* name, unsigned millivolts) {
    uint32_t address = 0;

    if (cmd_db_find(name, &address, NULL, NULL) != 0 || !address || (address & 15U) ||
        (address >> 16) != 4U) {
        slog("cam_rails: RPMh resource %s unavailable (%08x)\n", name, address);
        return -1;
    }
    /* VRM payload uV/1000, mode 7 = HPM, enable = 1. */
    if (rpmh_write(address, millivolts) || rpmh_write(address + 8, 7) || rpmh_write(address + 4, 1))
        return -1;
    slog("cam_rails: %s=%umV enabled\n", name, millivolts);
    return 0;
}

/* CAMCC hangs off MMCX; without this vote its PLL analog core is unpowered (lock timeout). */
static int rpmh_vote_pd(const char* name) {
    uint32_t addr = 0, aux_off = 0, aux_len = 0;
    uint32_t n, count, i;
    int corner;

    if (cmd_db_find(name, &addr, &aux_off, &aux_len) != 0 || addr == 0) {
        slog("cam_rails: %s not found in cmd-db\n", name);
        return -1;
    }
    n = aux_len / 2U;
    count = n;
    for (i = 1; i < n; i++) {
        if (cd16(aux_off + i * 2U) == 0) {
            count = i;
            break;
        }
    }
    if (count == 0)
        count = 1;
    corner = (int)count - 1;
    if (rpmh_write(addr, (uint32_t)corner) != 0)
        return -1;
    slog("cam_rails: %s addr=%x levels=%u voted corner %d\n", name, addr, count, corner);
    return 0;
}

/* BCM max vote: commit + valid + peak 0x3fff; keeps the camera NoC->DDR path alive. */
#define BCM_MAX_VOTE 0x60003fffU
static int rpmh_bcm_max(const char* name) {
    uint32_t addr = 0;

    if (cmd_db_find(name, &addr, NULL, NULL) != 0 || addr == 0) {
        slog("cam_rails: BCM %s not in cmd-db\n", name);
        return -1;
    }
    if (rpmh_write(addr, BCM_MAX_VOTE) != 0) {
        slog("cam_rails: BCM %s vote failed addr=%x\n", name, addr);
        return -1;
    }
    slog("cam_rails: BCM %s addr=%x max voted\n", name, addr);
    return 0;
}

int cam_rails_init(void) {
    int rc = 0;

    rsc_detect();
    /* CAMCC is a child of MMCX; cx is already voted by the GPU, vote mmcx + mx for PLL lock. */
    if (rpmh_vote_pd("mmcx.lvl") != 0)
        rc = -1;
    if (rpmh_vote_pd("mx.lvl") != 0)
        rc = -1;
    /* MM0/MM1 BCMs carry VFE->DDR NoC bandwidth; without them every VFE write bus-violates. */
    if (rpmh_bcm_max("MM0") != 0)
        rc = -1;
    if (rpmh_bcm_max("MM1") != 0)
        rc = -1;
    /* CSIPHY3 (shared with CSIPHY2): ldob3 1.2V PLL, ldob6 0.88V PHY. */
    if (rpmh_supply("ldob3", 1200) != 0)
        rc = -1;
    if (rpmh_supply("ldob6", 880) != 0)
        rc = -1;
    cam_delay_us(1000);
    return rc;
}

/* Caller asserts reset before this and releases it after MCLK is up. */
int cam_rails_sensor_supplies(void) {
    int rc = 0;

    if (rpmh_supply("ldoc11", 2800) != 0)
        rc = -1; /* vdda */
    cam_delay_us(2000);
    cam_pinmux_gpio(44U, 0U); /* vddd: GPIO44 1.2V */
    cam_gpio_output(44U, 1);
    cam_delay_us(2000);
    if (rpmh_supply("ldoc2", 1800) != 0)
        rc = -1; /* vddio */
    cam_delay_us(2000);
    return rc;
}

/* gpio17 MCLK3: func 1, 6 mA; call only after supplies are up so MCLK never back-powers the sensor.
 */
void cam_rails_mclk_pin(void) {
    uint32_t ctl = cam_rd(TLMM_VA, 17U * 0x1000U);

    ctl &= ~((0x0fU << 2) | (7U << 6) | 3U);
    ctl |= (1U << 2) | (2U << 6);
    cam_wr(TLMM_VA, 17U * 0x1000U, ctl);
    (void)cam_rd(TLMM_VA, 17U * 0x1000U);
}