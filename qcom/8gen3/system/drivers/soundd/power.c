/* SPDX-License-Identifier: GPL-2.0-only */
/* WCD9385 microphone supply votes (S10B 1.8 V, BOB-C1 3.032 V).
 *
 * Ported from the mic-supply half of gaokun-snd/power.c.  The reference takes
 * a systemd io-resource lease around the shared apps-RSC TCS0; ewokos has no
 * such lease, so this driver uses the same "refuse an active transaction"
 * convention as system/libs/adreno/src/adreno_rpmh.c and waits briefly for an
 * in-flight AMC to finish before voting.  Called once on the feeder thread
 * during the first capture bring-up. */
#include "power.h"
#include "protocol.h"

#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>
#include <unistd.h>
#include <string.h>

#include <qcom8gen3_rpmh_tcs.h>
#include "gk_host.h"

#define CMD_DB_VA 0x5300400000ULL
#define RSC_VA 0x5300500000ULL
#define CMD_DB_PA 0x80860000ULL
#define RSC_PA 0x18220000ULL
#define CMD_DB_BYTES 0x20000U
#define RSC_BYTES 0x10000U
#define TCS_BASE (RSC_VA + QCOM8GEN3_RSC_TCS_OFFSET)
#define AMC_ENABLE (1U << 16)
#define AMC_TRIGGER (1U << 24)

static uint32_t control = 0x14, status = 0x18, enable = 0x1c;
static uint32_t msgid = 0x30, address_reg = 0x34, data_reg = 0x38;
static uint32_t command_status = 0x3c;

static uint32_t rd(uint32_t off)
{
    return *(volatile uint32_t *)(TCS_BASE + off);
}

static void wr(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(TCS_BASE + off) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int wait_value(uint32_t off, uint32_t mask, uint32_t value, uint64_t timeout)
{
    uint64_t start = gk_now_ns();
    do {
        if ((rd(off) & mask) == value) return 0;
        gk_sleep_ns(100000ULL);
    } while (gk_now_ns() - start < timeout);
    return -1;
}

static int write_checked(uint32_t off, uint32_t value)
{
    wr(off, value);
    return wait_value(off, 0xffffffffU, value, 20000000ULL);
}

static int rpmh_owned(uint32_t address, uint32_t value)
{
    if (wait_value(status, 1, 1, 100000000ULL)) return -1;
    uint32_t c = rd(control) & ~AMC_TRIGGER;
    if (write_checked(control, c) || write_checked(control, c & ~AMC_ENABLE) ||
        write_checked(enable, 0)) return -2;
    wr(QCOM8GEN3_RSC_IRQ_CLEAR, 1);
    if (wait_value(QCOM8GEN3_RSC_IRQ_STATUS, 1, 0, 20000000ULL)) return -3;
    wr(QCOM8GEN3_RSC_IRQ_ENABLE, rd(QCOM8GEN3_RSC_IRQ_ENABLE) | 1);
    wr(msgid, 0x10108U); wr(address_reg, address); wr(data_reg, value);
    if (write_checked(enable, 1) || write_checked(control, AMC_ENABLE)) return -4;
    wr(control, AMC_ENABLE | AMC_TRIGGER);
    if (wait_value(QCOM8GEN3_RSC_IRQ_STATUS, 1, 1, 500000000ULL)) return -5;
    c = rd(control) & ~AMC_TRIGGER;
    if (write_checked(control, c) || write_checked(control, 0) ||
        write_checked(enable, 0)) return -6;
    wr(QCOM8GEN3_RSC_IRQ_CLEAR, 1);
    if (wait_value(QCOM8GEN3_RSC_IRQ_STATUS, 1, 0, 20000000ULL) ||
        wait_value(status, 1, 1, 100000000ULL)) return -7;
    return 0;
}

static int rpmh(uint32_t address, uint32_t value)
{
    /* Another direct RPMh client (adreno_rpmh, pcie, sdcc2) may hold TCS0
     * for a few milliseconds.  Wait briefly, then fail instead of stomping an
     * active AMC transaction. */
    for (unsigned i = 0; i < 100; i++) {
        if (!(rd(control) & (AMC_ENABLE | AMC_TRIGGER)))
            break;
        gk_sleep_ns(1000000ULL);
    }
    if (rd(control) & (AMC_ENABLE | AMC_TRIGGER)) {
        slog("gaokun-snd: RPMh TCS0 busy; mic supply vote skipped\n");
        return -1;
    }
    int rc = rpmh_owned(address, value);
    if (rc)
        slog("gaokun-snd: RPMh failed rc=%d addr=%x data=%x irq=%x cmd=%x\n",
             rc, address, value, rd(QCOM8GEN3_RSC_IRQ_STATUS), rd(command_status));
    return rc ? -1 : 0;
}

static int cmd_db(const char *name, uint32_t *address, uint32_t *level)
{
    const uint8_t *db = (const uint8_t *)(uintptr_t)CMD_DB_VA;
    if (gk_audio_le32(db + 4) != 0x0c0330dbU) return -1;
    char id[8] = {0};
    for (unsigned i = 0; i < 8 && name[i]; i++) id[i] = name[i];
    for (unsigned i = 0; i < 8; i++) {
        const uint8_t *r = db + 8 + i * 16;
        if (!gk_audio_le16(r)) continue;
        uint32_t off = 144 + gk_audio_le16(r + 2), count = gk_audio_le16(r + 6);
        if (off > CMD_DB_BYTES || count > (CMD_DB_BYTES - off) / 24) return -1;
        for (unsigned j = 0; j < count; j++) {
            const uint8_t *e = db + off + 24 * j;
            unsigned k;
            for (k = 0; k < 8; k++) if (e[k] != (uint8_t)id[k]) break;
            if (k != 8) continue;
            *address = gk_audio_le32(e + 16);
            uint32_t aux = 144 + gk_audio_le16(r + 4) + gk_audio_le16(e + 22);
            uint32_t len = gk_audio_le16(e + 20);
            if (!*address || aux > CMD_DB_BYTES || len > CMD_DB_BYTES - aux || (len & 1U))
                return -1;
            *level = 0;
            for (unsigned n = 1; n < len / 2; n++) {
                if (!gk_audio_le16(db + aux + 2 * n)) break;
                *level = n;
            }
            return 0;
        }
    }
    return -1;
}

static int mic_supply_map(void)
{
    static int mapped;
    if (mapped) return 0;
    if (syscall3(SYS_MEM_MAP, (ewokos_addr_t)CMD_DB_VA,
            (ewokos_addr_t)CMD_DB_PA, (ewokos_addr_t)CMD_DB_BYTES) != CMD_DB_VA ||
        syscall3(SYS_MEM_MAP, (ewokos_addr_t)RSC_VA,
            (ewokos_addr_t)RSC_PA, (ewokos_addr_t)RSC_BYTES) != RSC_VA)
        return -1;
    uint32_t id = *(volatile uint32_t *)(uintptr_t)RSC_VA;
    if (((id >> 16) & 0xffU) >= 3) {
        control = 0x24; status = 0x28; enable = 0x2c;
        msgid = 0x34; address_reg = 0x38; data_reg = 0x3c; command_status = 0x40;
    }
    mapped = 1;
    return 0;
}

int gaokun_audio_mic_power_on(void)
{
    uint32_t s10b, bob, unused;
    if (mic_supply_map()) {
        slog("gaokun-snd: WCD mic supply window map failed\n");
        return -1;
    }
    /* gaokun3: S10B feeds WCD9385 VDDIO/VDDRXTX/VDD_BUCK; BOB C1 feeds its
     * MICBIAS regulator. S10B alone does not power the DMICs. BOB's first
     * supported step above the DTS minimum 3008mV is 3032mV. Both rails are
     * shared/always-on in the DTS; never turn them off here. */
    if (cmd_db("smpb10", &s10b, &unused) || cmd_db("bobc1", &bob, &unused)) {
        slog("gaokun-snd: missing WCD mic supply smpb10/bobc1\n");
        return -1;
    }
    if (rpmh(s10b, 1800) || rpmh(s10b + 8, 7) || rpmh(s10b + 4, 1) ||
        rpmh(bob, 3032) || rpmh(bob + 8, 6) || rpmh(bob + 4, 1)) return -1;
    slog("gaokun-snd: WCD mic supplies S10B=1800mV BOB-C1=3032mV enabled\n");
    return 0;
}
