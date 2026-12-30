#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kprintf.h>
#include <stdint.h>
#include <string.h>
#include "hw_arch.h"
#include "machine_conf.h"

/* PSCI SYSTEM_RESET (SMC32 fast call) for /bin/reboot and boot-failure
 * fallback.  Also owns the SYS_PLATFORM_CTL watchdog ops used by
 * /bin/boot-watchdog. */
#define PSCI_SYSTEM_RESET 0x84000009UL
#define PSCI_SYSTEM_OFF   0x84000008UL
#define SMCCC_TRNG_RND64  0xC4000053UL

typedef struct {
    uint64_t a0, a1, a2, a3;
} arm_smccc_res_t;

extern void arm_smccc_smc(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
        uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
        arm_smccc_res_t* res);

static int dgx_trng_fill(uint8_t* out, uint32_t len) {
    uint32_t done = 0;
    int tries = 0;
    while (done < len) {
        arm_smccc_res_t res;
        uint32_t chunk = len - done;
        uint64_t words[3];
        uint8_t tmp[24];
        if (chunk > sizeof(tmp))
            chunk = sizeof(tmp);
        arm_smccc_smc(SMCCC_TRNG_RND64, (uint64_t)chunk * 8u,
                0, 0, 0, 0, 0, 0, &res);
        if ((int64_t)res.a0 == 0) {
            words[0] = res.a3;
            words[1] = res.a2;
            words[2] = res.a1;
            memcpy(tmp, words, sizeof(tmp));
            memcpy(out + done, tmp, chunk);
            done += chunk;
            tries = 0;
        } else if ((int64_t)res.a0 == -3) {
            if (++tries >= 20)
                return -1;
        } else {
            return -1;
        }
    }
    return 0;
}

void dgx_system_reset(void) {
    arm_smccc_res_t res;
    dgx_dbg_puts("dgx: PSCI SYSTEM_RESET\n");
    __asm__ volatile("dsb sy" ::: "memory");
    arm_smccc_smc(PSCI_SYSTEM_RESET, 0, 0, 0, 0, 0, 0, 0, &res);
    dgx_dbg_puts("dgx: SYSTEM_RESET returned a0=");
    dgx_dbg_hex(res.a0);
    dgx_dbg_puts(" (failed)\n");
}

ewokos_addr_t platform_control_arch(ewokos_addr_t op, ewokos_addr_t arg,
        ewokos_addr_t size) {
    switch (op) {
    case DGX_PLATFORM_RESET:
        dgx_log_flush();
        dgx_system_reset();
        return (ewokos_addr_t)-1;
    case DGX_PLATFORM_POWEROFF: {
        arm_smccc_res_t res;
        dgx_dbg_puts("dgx: PSCI SYSTEM_OFF\n");
        dgx_log_flush();
        __asm__ volatile("dsb sy" ::: "memory");
        arm_smccc_smc(PSCI_SYSTEM_OFF, 0, 0, 0, 0, 0, 0, 0, &res);
        dgx_dbg_puts("dgx: SYSTEM_OFF returned a0=");
        dgx_dbg_hex(res.a0);
        dgx_dbg_puts(" (failed)\n");
        return (ewokos_addr_t)-1;
    }
    case DGX_PLATFORM_WDT_PET:
        if (!dgx_wdt_present)
            return (ewokos_addr_t)-1;
        dgx_wdt_pet();
        return 0;
    case DGX_PLATFORM_WDT_START:
        return dgx_wdt_start((uint32_t)arg) == 0 ? 0 : (ewokos_addr_t)-1;
    case DGX_PLATFORM_WDT_STOP:
        if (!dgx_wdt_present)
            return (ewokos_addr_t)-1;
        dgx_wdt_stop();
        return 0;
    case DGX_PLATFORM_WDT_STATUS:
        return (ewokos_addr_t)dgx_wdt_status();
    case DGX_PLATFORM_RTC_EPOCH:
        return dgx_rtc_epoch ? (ewokos_addr_t)dgx_rtc_epoch : (ewokos_addr_t)-1;
    case DGX_PLATFORM_KMSG_READ:
        if (size > DGX_LOG_SLOT_PAYLOAD)
            return (ewokos_addr_t)-1;
        if (size == 0)
            return 0;
        if (!user_write_ok(get_current_proc(), arg, size))
            return (ewokos_addr_t)-1;
        return (ewokos_addr_t)kout_log_read((char*)arg, (uint32_t)size);
    case DGX_PLATFORM_LOG_BEGIN: {
        int r = dgx_log_begin();
        return r < 0 ? (ewokos_addr_t)-1 : (ewokos_addr_t)r;
    }
    case DGX_PLATFORM_LOG_WRITE:
        if (size == 0 || size > DGX_LOG_SLOT_PAYLOAD)
            return (ewokos_addr_t)-1;
        if (!user_read_ok(get_current_proc(), arg, size))
            return (ewokos_addr_t)-1;
        return dgx_log_write((const void*)arg, (uint32_t)size) == 0 ?
                0 : (ewokos_addr_t)-1;
    case DGX_PLATFORM_LOG_FLUSH:
        return dgx_log_flush() == 0 ? 0 : (ewokos_addr_t)-1;
    case DGX_PLATFORM_PCI_CFG_READ:
    case DGX_PLATFORM_PCI_CFG_WRITE: {
        if (size != sizeof(dgx_pci_cfg_t))
            return (ewokos_addr_t)-1;
        proc_t* cproc = get_current_proc();
        if (cproc == NULL ||
                !user_read_ok(cproc, arg, sizeof(dgx_pci_cfg_t)))
            return (ewokos_addr_t)-1;
        if (op == DGX_PLATFORM_PCI_CFG_READ &&
                !user_write_ok(cproc, arg, sizeof(dgx_pci_cfg_t)))
            return (ewokos_addr_t)-1;
        dgx_pci_cfg_t c;
        memcpy(&c, (const void*)arg, sizeof(c));
        if (op == DGX_PLATFORM_PCI_CFG_READ) {
            uint32_t v = 0;
            if (dgx_pci_cfg_read(c.seg, c.bus, c.dev, c.fn, c.off,
                        c.width, &v) != 0)
                return (ewokos_addr_t)-1;
            c.val = v;
            memcpy((void*)arg, &c, sizeof(c));
            return 0;
        }
        return dgx_pci_cfg_write(c.seg, c.bus, c.dev, c.fn, c.off,
                c.width, c.val) == 0 ? 0 : (ewokos_addr_t)-1;
    }
    case DGX_PLATFORM_NVME_INFO: {
        if (size != sizeof(dgx_nvme_info_t))
            return (ewokos_addr_t)-1;
        proc_t* cproc = get_current_proc();
        if (cproc == NULL ||
                !user_write_ok(cproc, arg, sizeof(dgx_nvme_info_t)))
            return (ewokos_addr_t)-1;
        dgx_nvme_info_t info;
        memset(&info, 0, sizeof(info));
        int r = dgx_nvme_block_info(&info.sectors, &info.block_size);
        info.present = (r == 0) ? 1 : 0;
        memcpy((void*)arg, &info, sizeof(info));
        return r == 0 ? 0 : (ewokos_addr_t)-1;
    }
    case DGX_PLATFORM_NVME_READ:
    case DGX_PLATFORM_NVME_WRITE: {
        if (size != sizeof(dgx_nvme_req_t))
            return (ewokos_addr_t)-1;
        proc_t* cproc = get_current_proc();
        if (cproc == NULL ||
                !user_read_ok(cproc, arg, sizeof(dgx_nvme_req_t)) ||
                !user_write_ok(cproc, arg, sizeof(dgx_nvme_req_t)))
            return (ewokos_addr_t)-1;
        dgx_nvme_req_t req;
        memcpy(&req, (const void*)arg, sizeof(req));
        uint64_t bytes = (uint64_t)req.sectors * 512ULL;
        if (bytes > ~0ULL / 2u || req.buf == 0)
            return (ewokos_addr_t)-1;
        int r;
        if (op == DGX_PLATFORM_NVME_READ) {
            if (!user_write_ok(cproc, req.buf, bytes))
                return (ewokos_addr_t)-1;
            r = dgx_nvme_block_read(req.lba, (void*)req.buf, req.sectors);
        } else {
            if (!user_read_ok(cproc, req.buf, bytes))
                return (ewokos_addr_t)-1;
            r = dgx_nvme_block_write(req.lba, (const void*)req.buf,
                    req.sectors);
        }
        if (r != 0)
            return (ewokos_addr_t)-1;
        req.status = req.sectors;
        memcpy((void*)arg, &req, sizeof(req));
        return 0;
    }
    case DGX_PLATFORM_NVME_FLUSH:
        return dgx_log_flush() == 0 ? 0 : (ewokos_addr_t)-1;
    case DGX_PLATFORM_TRNG: {
        proc_t* cproc = get_current_proc();
        uint8_t tmp[256];
        uint32_t off = 0;
        if (size == 0)
            return 0;
        if (size > 4096 || cproc == NULL ||
                !user_write_ok(cproc, arg, size))
            return (ewokos_addr_t)-1;
        while (off < (uint32_t)size) {
            uint32_t n = (uint32_t)size - off;
            if (n > sizeof(tmp))
                n = sizeof(tmp);
            if (dgx_trng_fill(tmp, n) != 0)
                return (ewokos_addr_t)-1;
            memcpy((void*)(arg + off), tmp, n);
            off += n;
        }
        return 0;
    }
    case DGX_PLATFORM_ACPI_FIND:
    case DGX_PLATFORM_ACPI_ENUM: {
        if (size != sizeof(dgx_acpi_device_t))
            return (ewokos_addr_t)-1;
        proc_t* cproc = get_current_proc();
        if (cproc == NULL ||
                !user_read_ok(cproc, arg, sizeof(dgx_acpi_device_t)) ||
                !user_write_ok(cproc, arg, sizeof(dgx_acpi_device_t)))
            return (ewokos_addr_t)-1;
        dgx_acpi_device_t dev;
        memcpy(&dev, (const void*)arg, sizeof(dev));
        dev.hid[sizeof(dev.hid) - 1] = 0;
        int r = op == DGX_PLATFORM_ACPI_FIND ?
                dgx_acpi_find_device(dev.hid, dev.uid, &dev) :
                dgx_acpi_enum_device(dev.hid, dev.index, &dev);
        if (r != 0)
            return (ewokos_addr_t)-1;
        memcpy((void*)arg, &dev, sizeof(dev));
        return 0;
    }
    case DGX_PLATFORM_ACPI_CPPC: {
        uint64_t base = 0;
        if (dgx_acpi_cppc_base(&base) != 0)
            return (ewokos_addr_t)-1;
        return (ewokos_addr_t)base;
    }
    case DGX_PLATFORM_NVME_SMART: {
        if (size != sizeof(dgx_nvme_smart_t))
            return (ewokos_addr_t)-1;
        proc_t* cproc = get_current_proc();
        if (cproc == NULL ||
                !user_write_ok(cproc, arg, sizeof(dgx_nvme_smart_t)))
            return (ewokos_addr_t)-1;
        dgx_nvme_smart_t st;
        extern int dgx_nvme_smart(dgx_nvme_smart_t* out);
        if (dgx_nvme_smart(&st) != 0)
            return (ewokos_addr_t)-1;
        memcpy((void*)arg, &st, sizeof(st));
        return 0;
    }
    }
    return (ewokos_addr_t)-1;
}
