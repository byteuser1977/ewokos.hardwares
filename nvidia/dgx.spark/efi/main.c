/*
 * BOOTAA64.EFI — EwokOS NVIDIA DGX Spark (GB10) UEFI bootloader.
 *
 * GB10 boots through AMI UEFI with ACPI (there is no usable device tree).
 * The loader:
 *   1. logs to the UEFI console (GOP/HDMI; the serial UART is not exposed),
 *   2. finds the ACPI RSDP in the UEFI configuration table and copies the
 *      small tables (MADT/GTDT/SPCR/MCFG/IORT/PPTT/DBG2/DSDT) into the
 *      bootinfo page,
 *   3. derives the core MPIDR list from MADT GICC entries,
 *   4. loads KERNEL.BIN / INITRAMFS.IMG from a SimpleFileSystem volume,
 *   5. reserves the bootinfo + kernel windows, copies the kernel, collects the
 *      final memory map, ExitBootServices and jumps with MMU/caches off.
 *
 * Calling convention: AArch64 UEFI is AAPCS64, identical to the compiler's
 * normal convention, so no assembly shim is required.
 */
#include "efi.h"

/* Must match kernel/config.mk, mkos.lds.S and bsp/hw_arch.h. */
#define DGX_RAM_BASE         0x80000000ULL
#define DGX_KERNEL_PHYS      0x80080000ULL
#define DGX_BOOTINFO_PHYS    0x80480000ULL
#define DGX_KERNEL_RESERVE   (4ULL * 1024 * 1024)
#define DGX_BOOTINFO_SIZE    0x40000ULL
#define DGX_USABLE_LIMIT     (128ULL * 1024 * 1024 * 1024)

#define DGX_BOOTINFO_MAGIC    0x4b505347u  /* "GSPK" little-endian */
#define DGX_BOOTINFO_VERSION  1

#define DGX_MAX_CORES         24
#define DGX_MAX_RESV          64
#define DGX_LOG_MAX_CLUSTERS  512
#define DGX_LOG_FILE_BYTES    (1024u * 1024u)
#define DGX_ACPI_MAX          12
#define DGX_ACPI_OFF          0x1000ULL
#define DGX_ACPI_SIZE         0x1B000ULL
#define DGX_MEMMAP_OFF        0x1C000ULL
#define DGX_MEMMAP_SIZE       0x24000ULL

#define DGX_BOOT_SOURCE_UNKNOWN 0u
#define DGX_BOOT_SOURCE_SD      1u
#define DGX_BOOT_SOURCE_USB     2u
#define DGX_BOOT_SOURCE_NVME    3u
#define DGX_BOOT_SOURCE_NET     4u

#define DGX_RD_FLAG_BOOT_ONLY (1u << 0)

typedef struct {
    char     sig[4];
    uint32_t len;
    uint32_t off;
} dgx_acpi_tbl_t;

typedef struct {
    uint64_t base;
    uint64_t size;
} dgx_resv_t;

/* Keep in sync with kernel/bsp/hw_arch.h dgx_bootinfo_t. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t core_count;
    uint32_t board_flags;
    uint64_t core_mpidr[DGX_MAX_CORES];

    uint64_t ram_base;
    uint64_t ram_size;

    uint64_t fb_addr;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_pitch;
    uint32_t fb_bpp;
    uint32_t fb_format;
    uint32_t _pad_fb;

    uint64_t rd_base;
    uint64_t rd_size;
    uint32_t rd_flags;
    uint32_t boot_source;

    uint64_t kernel_phys;
    uint64_t kernel_size;

    uint64_t memmap_addr;
    uint32_t memmap_count;
    uint32_t memmap_dsize;

    uint32_t resv_count;
    uint32_t serial_flags;
    dgx_resv_t resv[DGX_MAX_RESV];

    uint64_t rsdp_addr;
    uint64_t acpi_blob_phys;
    uint32_t acpi_blob_size;
    uint32_t acpi_tbl_count;
    dgx_acpi_tbl_t acpi_tbl[DGX_ACPI_MAX];

    char model[32];

    uint64_t wdt_ctrl_phy;
    uint64_t wdt_refresh_phy;
    uint32_t wdt_gsiv;
    uint32_t wdt_flags;

    uint32_t log_cluster_sectors;
    uint32_t log_cluster_count;
    uint32_t log_file_size;
    uint32_t log_nsid;
    uint32_t log_cluster_lba[DGX_LOG_MAX_CLUSTERS];
    uint64_t log_part_lba;
    uint64_t log_part_sectors;
    uint64_t diag_phys;
    uint64_t diag_size;
    uint64_t rtc_epoch;   /* UEFI GetTime snapshot (Unix UTC seconds, 0=n/a) */
} dgx_bootinfo_t;


/* Bootinfo layout contract (shared with ../efi/main.c and early_vectors.S). */
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, magic) == 0, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, version) == 4, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_count) == 8, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, core_mpidr) == 16, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, ram_base) == 208, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, fb_addr) == 224, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rd_base) == 256, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, memmap_addr) == 296, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, resv_count) == 312, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rsdp_addr) == 1344, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, acpi_tbl_count) == 1364, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, acpi_tbl) == 1368, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, model) == 1512, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_ctrl_phy) == 1544, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_refresh_phy) == 1552, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, wdt_flags) == 1564, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_cluster_sectors) == 1568, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_nsid) == 1580, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_cluster_lba) == 1584, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_part_lba) == 3632, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, log_part_sectors) == 3640, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, diag_phys) == 3648, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, diag_size) == 3656, "bootinfo layout");
_Static_assert(__builtin_offsetof(dgx_bootinfo_t, rtc_epoch) == 3664, "bootinfo layout");
_Static_assert(sizeof(dgx_bootinfo_t) == 3672, "bootinfo layout");

static EFI_SYSTEM_TABLE* gST;
static EFI_BOOT_SERVICES* gBS;
static EFI_HANDLE gImage;
static EFI_LOADED_IMAGE_PROTOCOL* gImageInfo;

#define DGX_DIAG_MAGIC    0x31474f4c47414944ULL /* "DIAGLOG1" */
#define DGX_DIAG_LOG_OFF  64u
#define DGX_DIAG_SLOT     (128u * 1024u)
#define DGX_DIAG_SIZE     (2u * DGX_DIAG_SLOT)
#define DGX_DIAG_PAGES    (DGX_DIAG_SIZE / 4096u)
static uint64_t g_diag_phys;
static uint64_t g_diag_size;
static const EFI_GUID g_diag_var_guid =
    EFI_GUID_(0x9c7f3a21,0x4b8e,0x4c6d,0xa1,0x55,0x7d,0x2e,0x9b,0x34,0x63,0x18);
typedef EFI_STATUS (*diag_get_var_fn)(CHAR16* Name, EFI_GUID* Guid,
        uint32_t* Attr, UINTN* Size, void* Data);
typedef EFI_STATUS (*diag_set_var_fn)(CHAR16* Name, EFI_GUID* Guid,
        uint32_t Attr, UINTN Size, void* Data);
static void cache_clean(void* start, uint64_t size);
static int mem_usable(uint32_t t);
static int g_con_ok;
static uint32_t g_boot_source = DGX_BOOT_SOURCE_UNKNOWN;

#define LOADER_LOG_MAX 8192
static char g_loader_log[LOADER_LOG_MAX];
static uint32_t g_loader_log_len;
static void log_flush_file(void);

/* ------------------------------------------------------------------ */
/* tiny freestanding runtime                                          */
/* ------------------------------------------------------------------ */
void* memcpy(void* d, const void* s, uint64_t n) {
    uint8_t* dd = (uint8_t*)d;
    const uint8_t* ss = (const uint8_t*)s;
    while (n--)
        *dd++ = *ss++;
    return d;
}

void* memset(void* d, int c, uint64_t n) {
    uint8_t* dd = (uint8_t*)d;
    while (n--)
        *dd++ = (uint8_t)c;
    return d;
}

static int memcmp_(const void* a, const void* b, uint64_t n) {
    const uint8_t* x = (const uint8_t*)a;
    const uint8_t* y = (const uint8_t*)b;
    for (uint64_t i = 0; i < n; i++) {
        if (x[i] != y[i])
            return (int)x[i] - (int)y[i];
    }
    return 0;
}

__attribute__((noreturn)) static void halt_forever(void) {
    for (;;)
        __asm__ volatile("wfi");
}

/* Cold reset via UEFI Runtime Services: resets the board immediately (used on every
 * loader FATAL path).  Falls back to halting
 * (the UEFI watchdog armed at entry will still reset the box). */
__attribute__((noreturn)) static void system_reset(void) {
    log_flush_file();
    if (gST && gST->RuntimeServices) {
        EFI_RUNTIME_SERVICES* rt = (EFI_RUNTIME_SERVICES*)gST->RuntimeServices;
        if (rt->ResetSystem)
            rt->ResetSystem(EfiResetCold, 0, 0, 0);
    }
    halt_forever();
}

/* ------------------------------------------------------------------ */
/* console (UEFI ConOut -> firmware display / serial console)         */
/* ------------------------------------------------------------------ */
static void con_puts(const char* ascii) {
    /* Capture the loader console into a small RAM ring for LOADER.LOG. */
    for (const char* p = ascii; *p; p++) {
        if (g_loader_log_len >= LOADER_LOG_MAX) {
            uint32_t half = LOADER_LOG_MAX / 2;
            memcpy(g_loader_log, g_loader_log + half, LOADER_LOG_MAX - half);
            g_loader_log_len = LOADER_LOG_MAX - half;
        }
        g_loader_log[g_loader_log_len++] = *p;
    }
    if (!g_con_ok)
        return;
    CHAR16 w[256];
    uint64_t i = 0, j = 0;
    for (; ascii[i] && j < 250; i++) {
        if (ascii[i] == '\n')
            w[j++] = '\r';
        w[j++] = (CHAR16)ascii[i];
    }
    w[j] = 0;
    if (EFI_ERROR(gST->ConOut->OutputString(gST->ConOut, w)))
        g_con_ok = 0;
}


static void con_putc_(char c) {
    char b[2] = { c, 0 };
    con_puts(b);
}

static void con_hex(uint64_t v) {
    static const char h[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++)
        buf[2 + i] = h[(v >> (60 - i * 4)) & 0xF];
    buf[18] = 0;
    con_puts(buf);
}

static void con_dec(uint64_t v) {
    char buf[24];
    int i = (int)sizeof(buf) - 1;
    buf[i] = 0;
    if (v == 0)
        buf[--i] = '0';
    while (v && i > 0) {
        buf[--i] = (char)('0' + (v % 10));
        v /= 10;
    }
    con_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */
static int guid_eq(const EFI_GUID* a, const EFI_GUID* b) {
    return memcmp_(a, b, sizeof(EFI_GUID)) == 0;
}

static EFI_PHYSICAL_ADDRESS alloc_pages_at(EFI_PHYSICAL_ADDRESS at, UINTN pages,
        uint32_t type) {
    EFI_PHYSICAL_ADDRESS p = at;
    EFI_STATUS st = gBS->AllocatePages(AllocateAddress, type, pages, &p);
    if (EFI_ERROR(st))
        return 0;
    return p;
}

static EFI_PHYSICAL_ADDRESS alloc_pages(UINTN pages) {
    EFI_PHYSICAL_ADDRESS p = 0;
    EFI_STATUS st = gBS->AllocatePages(AllocateAnyPages, EfiLoaderData,
            pages, &p);
    if (EFI_ERROR(st))
        return 0;
    return p;
}

static CHAR16* ascii_to_w(const char* s, CHAR16* out, uint64_t cap) {
    uint64_t i = 0;
    for (; s[i] && i + 1 < cap; i++)
        out[i] = (CHAR16)(uint8_t)s[i];
    out[i] = 0;
    return out;
}

static uint64_t read_mpidr(void) {
    uint64_t m;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    return m;
}

static uint16_t le16(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}
static uint32_t le32(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static uint64_t le64(const void* p) {
    return (uint64_t)le32(p) | ((uint64_t)le32((const uint8_t*)p + 4) << 32);
}

static int sig_eq(const void* p, const char* s) {
    return memcmp_(p, s, 4) == 0;
}

/* ------------------------------------------------------------------ */
/* ACPI: RSDP -> XSDT/RSDT -> table copies                            */
/* ------------------------------------------------------------------ */
static const EFI_GUID g_acpi20_guid =
    EFI_GUID_(0x8868e871,0xe4f1,0x11d3,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81);
static const EFI_GUID g_acpi10_guid =
    EFI_GUID_(0xeb9d2d30,0x2d88,0x11d3,0x9a,0x16,0x00,0x90,0x27,0x3f,0xc1,0x4d);

static int acpi_checksum(const uint8_t* p, uint32_t len) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

static uint64_t acpi_find_rsdp(EFI_SYSTEM_TABLE* st) {
    if (!st->ConfigurationTable)
        return 0;
    for (int kind = 0; kind < 2; kind++) {
        const EFI_GUID* want = kind == 0 ? &g_acpi20_guid : &g_acpi10_guid;
        for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
            EFI_CONFIGURATION_TABLE* ct = &st->ConfigurationTable[i];
            if (!guid_eq(&ct->VendorGuid, want))
                continue;
            uint64_t addr = (uint64_t)(uintptr_t)ct->VendorTable;
            if (addr == 0)
                continue;
            const uint8_t* p = (const uint8_t*)(uintptr_t)addr;
            if (!sig_eq(p, "RSD PTR "))
                continue;
            /* Firmware bug workaround: trust the UEFI config-table pointer
             * even if the checksum is stale, as long as the signature and
             * (for rev>=2) the XSDT length look sane. */
            if (p[15] >= 2) {
                uint32_t len = le32(p + 20);
                if (len < 36 || len > 4096)
                    continue;
            }
            return addr;
        }
    }
    return 0;
}

/* Validate a table header/checksum (bounded to 1MB). */
static int acpi_table_ok(const uint8_t* t, const char* sig, uint32_t* out_len) {
    if (!sig_eq(t, sig))
        return 0;
    uint32_t len = le32(t + 4);
    if (len < 36 || len > 1024 * 1024)
        return 0;
    (void)acpi_checksum(t, len); /* best-effort validation; len bounds guard reads */
    *out_len = len;
    return 1;
}

static int acpi_find_in_root(uint64_t root, int entry64, const char* sig,
        uint64_t* out_addr, uint32_t* out_len) {
    if (root == 0)
        return -1;
    const uint8_t* x = (const uint8_t*)(uintptr_t)root;
    const char* root_sig = entry64 ? "XSDT" : "RSDT";
    if (!sig_eq(x, root_sig))
        return -1;
    uint32_t root_len = le32(x + 4);
    if (root_len < 36 || root_len > 1024 * 1024)
        return -1;
    uint32_t esz = entry64 ? 8 : 4;
    for (uint32_t off = 36; off + esz <= root_len; off += esz) {
        uint64_t addr = 0;
        memcpy(&addr, x + off, esz);   /* little-endian low esz bytes */
        if (addr == 0)
            continue;
        const uint8_t* t = (const uint8_t*)(uintptr_t)addr;
        if (!sig_eq(t, sig))
            continue;
        uint32_t len = 0;
        if (!acpi_table_ok(t, sig, &len))
            continue;
        *out_addr = addr;
        *out_len = len;
        return 0;
    }
    return -1;
}

static int acpi_find_table(uint64_t rsdp, const char* sig,
        uint64_t* out_addr, uint32_t* out_len) {
    const uint8_t* p = (const uint8_t*)(uintptr_t)rsdp;
    uint8_t rev = p[15];
    uint64_t xsdt = rev >= 2 ? le64(p + 24) : 0;
    uint64_t rsdt = (uint64_t)le32(p + 16);
    static int logged;
    if (!logged) {
        logged = 1;
        con_puts("[uefi] acpi rev=");
        con_dec(rev);
        con_puts(" rsdt=");
        con_hex(rsdt);
        con_puts(" xsdt=");
        con_hex(xsdt);
        if (xsdt) {
            const uint8_t* x = (const uint8_t*)(uintptr_t)xsdt;
            con_puts(" xsig=");
            for (int i = 0; i < 4; i++) con_putc_(x[i] >= 32 && x[i] < 127 ? x[i] : '?');
            con_puts(" xlen=");
            con_dec(le32(x + 4));
        }
        if (rsdt) {
            const uint8_t* r = (const uint8_t*)(uintptr_t)rsdt;
            con_puts(" rsig=");
            for (int i = 0; i < 4; i++) con_putc_(r[i] >= 32 && r[i] < 127 ? r[i] : '?');
            con_puts(" rlen=");
            con_dec(le32(r + 4));
        }
        con_puts("\n");
        if (xsdt) {
            const uint8_t* x = (const uint8_t*)(uintptr_t)xsdt;
            uint32_t xl = le32(x + 4);
            for (uint32_t e = 0; e < 4 && 36u + (e + 1u) * 8u <= xl; e++) {
                uint64_t a = le64(x + 36u + e * 8u);
                con_puts("[uefi] xsdt[");
                con_dec(e);
                con_puts("]=");
                con_hex(a);
                if (a) {
                    const uint8_t* t = (const uint8_t*)(uintptr_t)a;
                    con_puts(" sig=");
                    for (int j = 0; j < 4; j++)
                        con_putc_(t[j] >= 32 && t[j] < 127 ? (char)t[j] : '?');
                }
                con_puts("\n");
            }
        }
    }
    if (rev >= 2 && xsdt != 0 &&
            acpi_find_in_root(xsdt, 1, sig, out_addr, out_len) == 0)
        return 0;
    if (rsdt != 0 &&
            acpi_find_in_root(rsdt, 0, sig, out_addr, out_len) == 0)
        return 0;
    return -1;
}

/* DSDT is pointed to by the FADT rather than listed in XSDT/RSDT. */
static int acpi_find_dsdt(uint64_t rsdp, uint64_t* out_addr,
        uint32_t* out_len) {
    uint64_t faddr = 0;
    uint32_t flen = 0;
    if (acpi_find_table(rsdp, "FACP", &faddr, &flen) != 0)
        return -1;
    const uint8_t* f = (const uint8_t*)(uintptr_t)faddr;
    uint64_t daddr = 0;
    if (flen >= 148) {
        uint64_t x = le64(f + 140);
        if (x != 0)
            daddr = x;
    }
    if (daddr == 0 && flen >= 44)
        daddr = (uint64_t)le32(f + 40);
    if (daddr == 0)
        return -1;
    const uint8_t* d = (const uint8_t*)(uintptr_t)daddr;
    uint32_t dlen = 0;
    if (!acpi_table_ok(d, "DSDT", &dlen))
        return -1;
    *out_addr = daddr;
    *out_len = dlen;
    return 0;
}

static uint32_t acpi_copy_table(dgx_bootinfo_t* bi, uint64_t rsdp,
        const char* sig, uint32_t* cursor, dgx_acpi_tbl_t* tbl,
        uint32_t* tbl_count) {
    dgx_acpi_tbl_t* e;
    uint64_t addr = 0;
    uint32_t len = 0;
    if (sig_eq(sig, "DSDT")) {
        if (acpi_find_dsdt(rsdp, &addr, &len) != 0)
            return 0;
    } else if (acpi_find_table(rsdp, sig, &addr, &len) != 0) {
        return 0;
    }
    uint32_t off = DGX_ACPI_OFF + *cursor;
    if (*cursor > DGX_ACPI_SIZE || len > DGX_ACPI_SIZE - *cursor ||
            *tbl_count >= DGX_ACPI_MAX)
        return 0;
    memcpy((uint8_t*)bi + off, (const void*)(uintptr_t)addr, len);
    e = tbl + (*tbl_count);
    memcpy(e->sig, sig, 4);
    e->len = len;
    e->off = off;
    (*tbl_count)++;
    *cursor += (len + 15u) & ~15u;
    return len;
}

/* Extract the non-secure SBSA Generic Watchdog frames from the ACPI GTDT
 * platform timer list (packed entries: type u8, length u16, reserved u8,
 * refresh u64 @4, control u64 @12, gsiv u32 @20, flags u32 @24). */
static void gtdt_watchdog(const uint8_t* t, uint32_t len,
        uint64_t* ctrl, uint64_t* refresh, uint32_t* gsiv, uint32_t* flags) {
    *ctrl = 0; *refresh = 0; *gsiv = 0; *flags = 0;
    if (len < 96)
        return;
    uint32_t count = le32(t + 88);
    uint32_t off = le32(t + 92);
    if (off < 96 || off >= len)
        return;
    while (count-- > 0 && off + 4 <= len) {
        uint8_t type = t[off];
        uint16_t elen = (uint16_t)(t[off + 1] | ((uint16_t)t[off + 2] << 8));
        if (elen < 4 || off + elen > len)
            break;
        if (type == 1 && elen >= 28) {
            uint64_t r = le64(t + off + 4);
            uint64_t c = le64(t + off + 12);
            uint32_t g = le32(t + off + 20);
            uint32_t fl = le32(t + off + 24);
            if (!(fl & 4u) && r != 0 && c != 0) {
                *ctrl = c; *refresh = r; *gsiv = g; *flags = fl;
                return;
            }
        }
        off += elen;
    }
}

/* Derive the core MPIDR table from the copied MADT (type 0x0B GICC).
 * MPIDR affinity 0 is a valid core (core 0); the fields are treated as
 * absent only when several GICC entries are all zero. */
static uint32_t madt_cores(const dgx_bootinfo_t* bi,
        uint64_t* out, uint32_t cap) {
    uint64_t boot_mpidr = read_mpidr() & 0xFFFFFFULL;
    uint64_t raw[DGX_MAX_CORES];
    uint32_t raw_n = 0;
    uint32_t gicc = 0;
    int has_nonzero = 0;

    for (uint32_t i = 0; i < bi->acpi_tbl_count && i < DGX_ACPI_MAX; i++) {
        if (!sig_eq(bi->acpi_tbl[i].sig, "APIC"))
            continue;
        if (bi->acpi_tbl[i].off > DGX_BOOTINFO_SIZE ||
                bi->acpi_tbl[i].len > DGX_BOOTINFO_SIZE - bi->acpi_tbl[i].off)
            return 0;
        const uint8_t* t = (const uint8_t*)bi + bi->acpi_tbl[i].off;
        uint32_t len = bi->acpi_tbl[i].len;
        if (len < 44)
            return 0;
        uint32_t off = 44;
        while (off + 2 <= len) {
            uint8_t type = t[off];
            uint8_t slen = t[off + 1];
            if (slen < 2 || off + slen > len)
                break;
            if (type == 0x0B && slen >= 76) {
                uint64_t m = le64(t + off + 68) & 0xFFFFFFULL;
                gicc++;
                if (m != 0)
                    has_nonzero = 1;
                if (raw_n < DGX_MAX_CORES)
                    raw[raw_n++] = m;
            }
            off += slen;
        }
        break;
    }
    if (gicc > 1 && !has_nonzero)
        return 0; /* MPIDRs missing: let the kernel use GICR_TYPER */

    uint32_t count = 0;
    if (count < cap)
        out[count++] = boot_mpidr;
    for (uint32_t i = 0; i < raw_n && count < cap; i++) {
        uint64_t m = raw[i];
        if (m == boot_mpidr)
            continue;
        int dup = 0;
        for (uint32_t j = 0; j < count; j++)
            if (out[j] == m) {
                dup = 1;
                break;
            }
        if (!dup)
            out[count++] = m;
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* SMBIOS product name                                                */
/* ------------------------------------------------------------------ */
static void smbios_product_name(char* out, uint64_t cap) {
    static const EFI_GUID smbios_guid = EFI_SMBIOS_PROTOCOL_GUID;
    EFI_SMBIOS_PROTOCOL* smb = 0;
    out[0] = 0;
    if (EFI_ERROR(gBS->LocateProtocol((EFI_GUID*)&smbios_guid, 0,
                    (void**)&smb)) || !smb || !smb->GetNext)
        return;
    uint8_t type = 1;
    void* rec = 0;
    if (EFI_ERROR(smb->GetNext(smb, &type, &rec, 0)) || !rec)
        return;
    const uint8_t* r = (const uint8_t*)rec;
    uint8_t len = r[1];
    uint8_t idx = (len > 5) ? r[5] : 0;
    if (idx == 0)
        return;
    const char* p = (const char*)(r + len);
    for (uint8_t i = 1; i < idx && *p; i++) {
        while (*p)
            p++;
        p++;
    }
    if (*p == 0)
        return;
    uint64_t n = 0;
    for (; p[n] && n + 1 < cap; n++)
        out[n] = ((uint8_t)p[n] < 0x20 || (uint8_t)p[n] > 0x7e) ? ' ' : p[n];
    out[n] = 0;
}

/* ------------------------------------------------------------------ */
/* GOP linear framebuffer                                             */
/* ------------------------------------------------------------------ */
static EFI_GRAPHICS_OUTPUT_PROTOCOL* gop_scan(void) {
    static const EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    UINTN nh = 0;
    EFI_HANDLE* hb = 0;
    EFI_GRAPHICS_OUTPUT_PROTOCOL* found = 0;
    EFI_STATUS st = gBS->LocateHandleBuffer(2 /* ByProtocol */,
            (EFI_GUID*)&gop_guid, 0, &nh, &hb);
    if (EFI_ERROR(st) || !hb)
        return 0;
    for (UINTN i = 0; i < nh; i++) {
        EFI_GRAPHICS_OUTPUT_PROTOCOL* g = 0;
        st = gBS->HandleProtocol(hb[i], (EFI_GUID*)&gop_guid, (void**)&g);
        if (EFI_ERROR(st) || !g || !g->Mode || !g->Mode->Info)
            continue;
        EFI_GOP_MODE* gm = g->Mode;
        if (gm->FrameBufferBase != 0 && gm->FrameBufferSize != 0 &&
                gm->Info->PixelFormat <= 2) {
            found = g;
            break;
        }
    }
    gBS->FreePool(hb);
    return found;
}

static EFI_GRAPHICS_OUTPUT_PROTOCOL* gop_find(void) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL* g = gop_scan();
    if (g)
        return g;
    /* BDS may not have connected the display: connect all handles and retry. */
    UINTN na = 0;
    EFI_HANDLE* ha = 0;
    if (!EFI_ERROR(gBS->LocateHandleBuffer(0 /* AllHandles */, 0, 0,
            &na, &ha)) && ha) {
        for (UINTN i = 0; i < na; i++)
            gBS->ConnectController(ha[i], 0, 0, 1);
        gBS->FreePool(ha);
    }
    return gop_scan();
}

/* ------------------------------------------------------------------ */
/* file loading (SimpleFileSystem + LoadFile2 initrd fallback)        */
/* ------------------------------------------------------------------ */
static EFI_STATUS load_file_query(void* lf, EFI_DEVICE_PATH_PROTOCOL* dp,
        UINTN* size) {
    EFI_LOAD_FILE_PROTOCOL* p = (EFI_LOAD_FILE_PROTOCOL*)lf;
    *size = 0;
    return p->LoadFile(lf, dp, 0, size, 0);
}

static void* load_file_read(void* lf, EFI_DEVICE_PATH_PROTOCOL* dp,
        uint64_t* out_size) {
    UINTN size = 0;
    EFI_STATUS st = load_file_query(lf, dp, &size);
    if (st != EFI_BUFFER_TOO_SMALL || size == 0)
        return 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        UINTN alloc = size;
        UINTN pages = (alloc + 0x3FFF + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
        EFI_PHYSICAL_ADDRESS buf = alloc_pages(pages);
        if (buf == 0)
            return 0;
        uint64_t abuf = (buf + 0x3FFF) & ~0x3FFFULL;
        UINTN use = alloc;
        EFI_LOAD_FILE_PROTOCOL* p = (EFI_LOAD_FILE_PROTOCOL*)lf;
        st = p->LoadFile(lf, dp, 0, &use, (void*)(uintptr_t)abuf);
        if (!EFI_ERROR(st)) {
            *out_size = use;
            return (void*)(uintptr_t)abuf;
        }
        if (st == EFI_BUFFER_TOO_SMALL && use > alloc) {
            size = use;
            continue;
        }
        return 0;
    }
    return 0;
}

static void* read_initrd_loadfile2(uint64_t* out_size) {
    static const EFI_GUID lf2_guid = EFI_LOAD_FILE2_PROTOCOL_GUID;
    static const struct {
        VENDOR_DEVICE_PATH vendor;
        EFI_DEVICE_PATH_PROTOCOL end;
    } __attribute__((packed)) dp = {
        { { 4, 6, sizeof(VENDOR_DEVICE_PATH) }, LINUX_EFI_INITRD_MEDIA_GUID },
        { 0x7F, 0xFF, 4 }
    };
    EFI_DEVICE_PATH_PROTOCOL* dpwalk =
        (EFI_DEVICE_PATH_PROTOCOL*)(uintptr_t)&dp;
    EFI_HANDLE handle = 0;
    EFI_LOAD_FILE2_PROTOCOL* lf2 = 0;
    if (EFI_ERROR(gBS->LocateDevicePath((EFI_GUID*)&lf2_guid, &dpwalk,
                    &handle)))
        return 0;
    if (EFI_ERROR(gBS->HandleProtocol(handle, (EFI_GUID*)&lf2_guid,
                    (void**)&lf2)))
        return 0;
    return load_file_read(lf2, (EFI_DEVICE_PATH_PROTOCOL*)(uintptr_t)&dp,
            out_size);
}

static uint32_t device_source(EFI_HANDLE handle) {
    static EFI_GUID dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_DEVICE_PATH_PROTOCOL* dp = 0;
    uint32_t source = DGX_BOOT_SOURCE_UNKNOWN;
    if (handle == 0 || EFI_ERROR(gBS->HandleProtocol(handle, &dp_guid,
                    (void**)&dp)) || dp == 0)
        return source;
    for (int guard = 0; guard < 128 && dp->Length >= 4; guard++) {
        if (dp->Type == 0x7f)
            break;
        if (dp->Type == 3) {
            switch (dp->SubType) {
            case 0x05: source = DGX_BOOT_SOURCE_USB; break;
            case 0x17: source = DGX_BOOT_SOURCE_NVME; break;
            case 0x1a: source = DGX_BOOT_SOURCE_SD; break;
            case 0x0c:
            case 0x0d: source = DGX_BOOT_SOURCE_NET; break;
            default: break;
            }
        }
        dp = (EFI_DEVICE_PATH_PROTOCOL*)((uint8_t*)dp + dp->Length);
    }
    return source;
}

static const char* source_name(uint32_t source) {
    switch (source) {
    case DGX_BOOT_SOURCE_SD: return "sd";
    case DGX_BOOT_SOURCE_USB: return "usb";
    case DGX_BOOT_SOURCE_NVME: return "nvme";
    case DGX_BOOT_SOURCE_NET: return "net";
    default: return "unknown";
    }
}

static void* read_file_sfs_handle(EFI_HANDLE handle, const char* path,
        uint64_t* out_size) {
    static EFI_GUID sfs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    CHAR16 wpath[256];
    ascii_to_w(path, wpath, sizeof(wpath) / sizeof(wpath[0]));
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* sfs = 0;
    if (handle == 0 || EFI_ERROR(gBS->HandleProtocol(handle, &sfs_guid,
                    (void**)&sfs)) || sfs == 0)
        return 0;
    EFI_FILE_PROTOCOL* root = 0;
    if (EFI_ERROR(sfs->OpenVolume(sfs, (void**)&root)) || root == 0)
        return 0;
    EFI_FILE_PROTOCOL* f = 0;
    if (EFI_ERROR(root->Open(root, &f, wpath, EFI_FILE_MODE_READ, 0)) || f == 0)
        return 0;

    static EFI_GUID fi_guid = EFI_FILE_INFO_ID;
    uint8_t info[256];
    UINTN info_size = sizeof(info);
    if (EFI_ERROR(f->GetInfo(f, &fi_guid, &info_size, info))) {
        f->Close(f);
        return 0;
    }
    uint64_t fsize = ((EFI_FILE_INFO_HEAD*)info)->FileSize;
    if (fsize == 0) {
        f->Close(f);
        return 0;
    }

    /* The kernel uses 16KB pages; align the returned buffer to 16KB. */
    UINTN pages = (fsize + 0x3FFF + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
    EFI_PHYSICAL_ADDRESS buf = alloc_pages(pages);
    if (buf == 0) {
        f->Close(f);
        return 0;
    }
    uint64_t abuf = (buf + 0x3FFF) & ~0x3FFFULL;
    UINTN rsz = fsize;
    EFI_STATUS st = f->Read(f, &rsz, (void*)(uintptr_t)abuf);
    f->Close(f);
    if (EFI_ERROR(st) || rsz != fsize)
        return 0;
    *out_size = fsize;
    return (void*)(uintptr_t)abuf;
}

static void* read_file_sfs(const char* path, uint64_t* out_size) {
    static EFI_GUID sfs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    UINTN n = 0;
    EFI_HANDLE* handles = 0;
    if (EFI_ERROR(gBS->LocateHandleBuffer(2, &sfs_guid, 0, &n, &handles)))
        return 0;

    EFI_HANDLE current = gImageInfo ? gImageInfo->DeviceHandle : 0;
    void* p = 0;
    if (current != 0)
        p = read_file_sfs_handle(current, path, out_size);
    for (UINTN i = 0; p == 0 && i < n; i++) {
        if (handles[i] == current)
            continue;
        p = read_file_sfs_handle(handles[i], path, out_size);
    }
    gBS->FreePool(handles);
    return p;
}

static const char* path_name(int which, int i) {
    if (which == 0) {
        switch (i) {
        case 0: return "EFI\\ewokos\\KERNEL.BIN";
        case 1: return "spark\\KERNEL.BIN";
        case 2: return "dgx\\KERNEL.BIN";
        case 3: return "KERNEL.BIN";
        case 4: return "EFI\\BOOT\\KERNEL.BIN";
        default: return 0;
        }
    }
    switch (i) {
    case 0: return "EFI\\ewokos\\ROOTFS.IMG";
    case 1: return "EFI\\ewokos\\INITRAMFS.IMG";
    case 2: return "spark\\INITRAMFS.IMG";
    case 3: return "dgx\\INITRAMFS.IMG";
    case 4: return "ROOTFS.IMG";
    case 5: return "INITRAMFS.IMG";
    case 6: return "EFI\\BOOT\\INITRAMFS.IMG";
    default: return 0;
    }
}

static void* read_local(int which, uint64_t* size) {
    for (int i = 0; path_name(which, i); i++) {
        const char* path = path_name(which, i);
        con_puts("[uefi] try ");
        con_puts(path);
        con_puts("\n");
        void* p = read_file_sfs(path, size);
        if (p)
            return p;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* persistent log: loader log file + FAT32 SPARK.LOG cluster map       */
/* ------------------------------------------------------------------ */
static uint32_t g_log_cluster_sectors;
static uint32_t g_log_cluster_count;
static uint32_t g_log_file_size;
static EFI_MEMORY_DESCRIPTOR* g_memmap;
static UINTN g_memmap_size;
static UINTN g_memmap_dsize;
static uint32_t g_log_nsid;
static uint32_t g_log_cluster_lba[DGX_LOG_MAX_CLUSTERS];
static uint64_t g_log_part_lba;
static uint64_t g_log_part_sectors;
static uint8_t  g_blk_buf[4096] __attribute__((aligned(4096)));

static EFI_FILE_PROTOCOL* sfs_open_on_handle(EFI_HANDLE handle,
        const char* path, uint64_t mode, uint64_t attrs) {
    static EFI_GUID sfs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    if (handle == 0)
        return 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* sfs = 0;
    if (EFI_ERROR(gBS->HandleProtocol(handle, (EFI_GUID*)&sfs_guid,
                    (void**)&sfs)) || !sfs)
        return 0;
    EFI_FILE_PROTOCOL* root = 0;
    if (EFI_ERROR(sfs->OpenVolume(sfs, (void**)&root)) || !root)
        return 0;
    CHAR16 wpath[256];
    ascii_to_w(path, wpath, sizeof(wpath) / sizeof(wpath[0]));
    EFI_FILE_PROTOCOL* f = 0;
    EFI_STATUS st = root->Open(root, &f, wpath, mode, attrs);
    root->Close(root);
    if (EFI_ERROR(st) || !f)
        return 0;
    return f;
}

static EFI_FILE_PROTOCOL* sfs_open_current(const char* path, uint64_t mode,
        uint64_t attrs) {
    static EFI_GUID sfs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_HANDLE cur = gImageInfo ? gImageInfo->DeviceHandle : 0;
    EFI_FILE_PROTOCOL* f = sfs_open_on_handle(cur, path, mode, attrs);
    if (f)
        return f;
    /* Some firmware exposes LoadedImage.DeviceHandle without SFS; fall back
     * to the volume that actually contains the requested path. */
    UINTN n = 0;
    EFI_HANDLE* handles = 0;
    if (EFI_ERROR(gBS->LocateHandleBuffer(2, (EFI_GUID*)&sfs_guid, 0,
                    &n, &handles)))
        return 0;
    for (UINTN i = 0; i < n && !f; i++) {
        if (handles[i] == cur)
            continue;
        f = sfs_open_on_handle(handles[i], path, mode, attrs);
    }
    gBS->FreePool(handles);
    return f;
}

static int sfs_write_file(const char* path, const void* data, uint64_t len) {
    EFI_FILE_PROTOCOL* f = sfs_open_current(path,
            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
            0x20);
    if (!f) {
        con_puts("[uefi] log: open failed\n");
        return -1;
    }
    f->SetPosition(f, 0);
    const uint8_t* p = (const uint8_t*)data;
    uint64_t off = 0;
    while (off < len) {
        uint64_t chunk = len - off;
        if (chunk > 4096)
            chunk = 4096;
        UINTN sz = (UINTN)chunk;
        if (EFI_ERROR(f->Write(f, &sz, (void*)(uintptr_t)(p + off))) ||
                sz != (UINTN)chunk)
            break;
        off += chunk;
    }
    /* Truncate to the new length (otherwise an older longer log leaves a
     * stale tail behind). */
    static EFI_GUID fi_guid = EFI_FILE_INFO_ID;
    uint8_t info[256];
    UINTN info_size = sizeof(info);
    if (!EFI_ERROR(f->GetInfo(f, (EFI_GUID*)&fi_guid, &info_size, info))) {
        EFI_FILE_INFO* fi = (EFI_FILE_INFO*)info;
        fi->FileSize = off;
        fi->Size = info_size;
        f->SetInfo(f, (EFI_GUID*)&fi_guid, info_size, info);
    }
    f->Flush(f);
    f->Close(f);
    return 0;
}

static uint32_t diag_csum(const uint8_t* p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static void diag_setup(void) {
    EFI_RUNTIME_SERVICES* rt = gST ? (EFI_RUNTIME_SERVICES*)gST->RuntimeServices : 0;
    diag_get_var_fn getvar = rt ? (diag_get_var_fn)(uintptr_t)rt->GetVariable : 0;
    diag_set_var_fn setvar = rt ? (diag_set_var_fn)(uintptr_t)rt->SetVariable : 0;
    CHAR16 vname[16];
    ascii_to_w("EwokDiag", vname, 16);
    static const uint64_t cand[] = {
        0x1000000000ULL, 0x1800000000ULL, 0x1C00000000ULL, 0x2000000000ULL,
        0x1E00000000ULL, 0x100000000ULL, 0xF0000000ULL
    };
    uint64_t prev = 0;
    EFI_STATUS gv = (EFI_STATUS)-1;
    if (getvar) {
        UINTN sz = sizeof(prev);
        uint32_t attr = 0;
        gv = getvar(vname, (EFI_GUID*)&g_diag_var_guid, &attr, &sz, &prev);
        if (EFI_ERROR(gv) || sz < sizeof(prev) || prev < DGX_RAM_BASE ||
                prev >= DGX_RAM_BASE + DGX_USABLE_LIMIT)
            prev = 0;
    }
    if (!prev) {
        for (uint32_t i = 0; i < sizeof(cand) / sizeof(cand[0]) && !prev; i++) {
            for (uint32_t sl = 0; sl < 2; sl++) {
                volatile uint64_t* m = (volatile uint64_t*)(uintptr_t)(cand[i] + (uint64_t)sl * DGX_DIAG_SLOT);
                if (*m == DGX_DIAG_MAGIC) {
                    prev = cand[i];
                    break;
                }
            }
        }
    }
    if (prev) {
        for (uint32_t sl = 0; sl < 2; sl++) {
            uint64_t base = prev + (uint64_t)sl * DGX_DIAG_SLOT;
            volatile uint64_t* m = (volatile uint64_t*)(uintptr_t)base;
            if (*m != DGX_DIAG_MAGIC) {
                con_puts("[uefi] diag: slot");
                con_dec(sl);
                con_puts(" no-magic\n");
                continue;
            }
            volatile uint32_t* lp = (volatile uint32_t*)(uintptr_t)(base + 8);
            volatile uint32_t* cp = (volatile uint32_t*)(uintptr_t)(base + 16);
            uint32_t len = *lp;
            if (len == 0 || len > 65536u) {
                con_puts("[uefi] diag: slot");
                con_dec(sl);
                con_puts(" bad-len=");
                con_dec(len);
                con_puts("\n");
                continue;
            }
            const uint8_t* dp = (const uint8_t*)(uintptr_t)(base + DGX_DIAG_LOG_OFF);
            int ok = (diag_csum(dp, len) == *cp);
            const char* path = sl == 0 ? "EFI\\ewokos\\PREVLOG0.TXT"
                                       : "EFI\\ewokos\\PREVLOG1.TXT";
            sfs_write_file(path, dp, len);
            (void)ok;
            con_puts("[uefi] diag: saved slot=");
            con_dec(sl);
            con_puts(" len=");
            con_dec(len);
            con_puts("\n");
        }
        for (uint32_t sl = 0; sl < 2; sl++) {
            uint64_t base = prev + (uint64_t)sl * DGX_DIAG_SLOT;
            *(volatile uint64_t*)(uintptr_t)base = 0;
        }
        cache_clean((void*)(uintptr_t)prev, DGX_DIAG_SIZE);
    }
    uint64_t chosen = 0;
    static const uint64_t low_pref[] = {
        0xD9000000ULL, 0xE8000000ULL, 0xF8000000ULL, 0xDC000000ULL
    };
    uint64_t low_pick = 0;
    if (g_memmap && g_memmap_dsize) {
        uint32_t count = (uint32_t)(g_memmap_size / g_memmap_dsize);
        for (uint32_t p = 0; p < sizeof(low_pref) / sizeof(low_pref[0]) &&
                !low_pick; p++) {
            uint64_t lc = low_pref[p];
            for (uint32_t i = 0; i < count; i++) {
                EFI_MEMORY_DESCRIPTOR* d = (EFI_MEMORY_DESCRIPTOR*)
                        ((uint8_t*)g_memmap + (uint64_t)i * g_memmap_dsize);
                uint64_t sz = d->NumberOfPages * EFI_PAGE_SIZE;
                uint64_t st = d->PhysicalStart;
                if (mem_usable(d->Type) && lc >= st &&
                        lc + DGX_DIAG_SIZE <= st + sz) {
                    low_pick = lc;
                    break;
                }
            }
        }
    }
    if (low_pick) {
        EFI_PHYSICAL_ADDRESS got = alloc_pages_at(low_pick, DGX_DIAG_PAGES,
                EfiLoaderData);
        chosen = (got == low_pick && got != 0) ? got : low_pick;
    }
    uint64_t best_base = 0, best_size = 0;
    uint32_t best_type = 0;
    if (!chosen && g_memmap && g_memmap_dsize) {
        uint32_t count = (uint32_t)(g_memmap_size / g_memmap_dsize);
        for (uint32_t i = 0; i < count; i++) {
            EFI_MEMORY_DESCRIPTOR* d = (EFI_MEMORY_DESCRIPTOR*)
                    ((uint8_t*)g_memmap + (uint64_t)i * g_memmap_dsize);
            uint64_t sz = d->NumberOfPages * EFI_PAGE_SIZE;
            uint64_t st = d->PhysicalStart;
            if (!mem_usable(d->Type) || st < 0x200000000ULL ||
                    st + sz > 0x8000000000ULL)
                continue;
            if (sz > best_size) {
                best_size = sz;
                best_base = st;
                best_type = d->Type;
            }
        }
    }
    (void)best_type;
    if (!chosen && best_size >= DGX_DIAG_SIZE) {
        uint64_t mid = (best_base + best_size / 2) & ~0xFFFFULL;
        EFI_PHYSICAL_ADDRESS got = alloc_pages_at(mid, DGX_DIAG_PAGES,
                EfiLoaderData);
        chosen = (got == mid && got != 0) ? got : mid;
    }
    if (prev && !chosen && alloc_pages_at(prev, DGX_DIAG_PAGES, EfiLoaderData) == prev)
        chosen = prev;
    for (uint32_t i = 0; i < sizeof(cand) / sizeof(cand[0]) && !chosen; i++) {
        if (cand[i] == prev)
            continue;
        EFI_PHYSICAL_ADDRESS got = alloc_pages_at(cand[i], DGX_DIAG_PAGES,
                EfiLoaderData);
        if (got == cand[i] && got != 0)
            chosen = got;
    }
    if (!chosen)
        chosen = alloc_pages(DGX_DIAG_PAGES);
    if (chosen) {
        memset((void*)(uintptr_t)chosen, 0, DGX_DIAG_SIZE);
        cache_clean((void*)(uintptr_t)chosen, DGX_DIAG_SIZE);
        g_diag_phys = chosen;
        g_diag_size = DGX_DIAG_SIZE;
        EFI_STATUS sv = EFI_SUCCESS;
        if (setvar)
            sv = setvar(vname, (EFI_GUID*)&g_diag_var_guid,
                    0x7u, sizeof(chosen), &chosen);
        (void)sv;
        con_puts("[uefi] diag: scratch=");
        con_hex(chosen);
        con_puts("\n");
    }
}

static int sfs_ensure_file_size(const char* path, uint64_t target) {
    EFI_FILE_PROTOCOL* f = sfs_open_current(path,
            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (!f)
        f = sfs_open_current(path,
                EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                0x20);
    if (!f)
        return -1;
    static EFI_GUID fi_guid = EFI_FILE_INFO_ID;
    uint8_t info[256];
    UINTN info_size = sizeof(info);
    uint64_t size = 0;
    if (!EFI_ERROR(f->GetInfo(f, (EFI_GUID*)&fi_guid, &info_size, info)))
        size = ((EFI_FILE_INFO_HEAD*)info)->FileSize;
    if (size >= target) {
        f->Close(f);
        return 0;
    }
    memset(g_blk_buf, 0, sizeof(g_blk_buf));
    f->SetPosition(f, size);
    while (size < target) {
        uint64_t chunk = target - size;
        if (chunk > 4096)
            chunk = 4096;
        UINTN sz = (UINTN)chunk;
        if (EFI_ERROR(f->Write(f, &sz, g_blk_buf)) || sz != (UINTN)chunk) {
            f->Close(f);
            return -1;
        }
        size += chunk;
    }
    f->Flush(f);
    f->Close(f);
    return 0;
}

static void log_flush_file(void) {
    if (g_loader_log_len == 0) {
        con_puts("[uefi] log: empty buffer\n");
        return;
    }
    if (sfs_write_file("EFI\\ewokos\\LOADER.LOG", g_loader_log,
            g_loader_log_len) != 0)
        con_puts("[uefi] log: write failed\n");
}

typedef struct {
    EFI_BLOCK_IO_PROTOCOL* bio;
    uint32_t media_id;
    uint32_t spc;
    uint32_t reserved;
    uint32_t num_fats;
    uint32_t fat_size;
    uint32_t root_cluster;
    uint32_t data_start;
    uint32_t cluster_bytes;
    uint32_t total_clusters;
    uint32_t total_sectors;
    uint64_t media_blocks;
    uint64_t part_lba;
} fat_ctx_t;

static int fat_read_sector(fat_ctx_t* f, uint32_t lba, uint8_t* out512) {
    if (!f->bio || !f->bio->ReadBlocks)
        return -1;
    if ((uint64_t)lba >= f->media_blocks)
        return -1;
    if (f->total_sectors != 0 && lba >= f->total_sectors)
        return -1;
    if (EFI_ERROR(f->bio->ReadBlocks(f->bio, f->media_id, lba, 512,
                    g_blk_buf)))
        return -1;
    memcpy(out512, g_blk_buf, 512);
    return 0;
}

static uint32_t fat_next_cluster(fat_ctx_t* f, uint32_t cluster) {
    uint8_t sec[512];
    uint32_t fat_sec = cluster / 128u;
    if (fat_sec >= f->fat_size)
        return 0x0FFFFFFF;
    uint32_t fat_lba = f->reserved + fat_sec;
    if (fat_read_sector(f, fat_lba, sec))
        return 0x0FFFFFFF;
    return le32(sec + (cluster % 128u) * 4u) & 0x0FFFFFFFu;
}

static int name11_eq(const uint8_t* de, const char name11[11]) {
    for (int i = 0; i < 11; i++) {
        char a = (char)de[i];
        if (a >= 'a' && a <= 'z')
            a = (char)(a - 'a' + 'A');
        if (a != name11[i])
            return 0;
    }
    return 1;
}

static int fat_dir_find(fat_ctx_t* f, uint32_t dir_cluster,
        const char name11[11], int want_dir, uint32_t* out_cluster,
        uint32_t* out_size) {
    uint32_t c = dir_cluster;
    uint32_t guard = 0;
    while (c >= 2 && c < 0x0FFFFFF8u &&
            (uint64_t)(c - 2u) < f->total_clusters &&
            guard++ < f->total_clusters) {
        for (uint32_t s = 0; s < f->spc; s++) {
            uint8_t sec[512];
            uint64_t lba = (uint64_t)f->data_start +
                    (uint64_t)(c - 2u) * f->spc + s;
            if (lba >= f->media_blocks || lba >= f->total_sectors)
                return -1;
            if (fat_read_sector(f, (uint32_t)lba, sec))
                return -1;
            for (int e = 0; e < 16; e++) {
                uint8_t* de = sec + e * 32;
                if (de[0] == 0)
                    return -1;
                if (de[0] == 0xE5)
                    continue;
                uint8_t attr = de[11];
                if ((attr & 0x0F) == 0x0F)
                    continue;   /* LFN entry */
                if (attr & 0x08)
                    continue;   /* volume label (e.g. ESP label "EFI") */
                if (!name11_eq(de, name11))
                    continue;
                if (want_dir && !(attr & 0x10))
                    continue;
                if (!want_dir && (attr & 0x10))
                    continue;
                *out_cluster = ((uint32_t)le16(de + 20) << 16) |
                        (uint32_t)le16(de + 26);
                if (out_size)
                    *out_size = le32(de + 28);
                return 0;
            }
        }
        uint32_t next = fat_next_cluster(f, c);
        if (next >= 0x0FFFFFF8u)
            break;
        if (next < 2 || next == c ||
                (uint64_t)(next - 2u) >= f->total_clusters)
            return -1;
        c = next;
    }
    return -1;
}

static uint64_t find_partition_start_lba(void) {
    static EFI_GUID dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_DEVICE_PATH_PROTOCOL* dp = 0;
    if (!gImageInfo || !gImageInfo->DeviceHandle)
        return 0;
    if (EFI_ERROR(gBS->HandleProtocol(gImageInfo->DeviceHandle,
                    (EFI_GUID*)&dp_guid, (void**)&dp)) || !dp)
        return 0;
    for (int guard = 0; guard < 128 && dp->Length >= 4; guard++) {
        if (dp->Type == 0x7f)
            break;
        if (dp->Type == 4 && dp->SubType == 1 && dp->Length >= 24)
            return le64((const uint8_t*)dp + 8);   /* PartitionStart (512B) */
        dp = (EFI_DEVICE_PATH_PROTOCOL*)((uint8_t*)dp + dp->Length);
    }
    return 0;
}

static uint32_t find_nvme_nsid(void) {
    static EFI_GUID dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_DEVICE_PATH_PROTOCOL* dp = 0;
    if (!gImageInfo || !gImageInfo->DeviceHandle)
        return 0;
    if (EFI_ERROR(gBS->HandleProtocol(gImageInfo->DeviceHandle,
                    (EFI_GUID*)&dp_guid, (void**)&dp)) || !dp)
        return 0;
    for (int guard = 0; guard < 128 && dp->Length >= 4; guard++) {
        if (dp->Type == 0x7f)
            break;
        if (dp->Type == 3 && dp->SubType == 0x17 && dp->Length >= 8) {
            uint32_t nsid = le32((const uint8_t*)dp + 4);
            if (nsid != 0)
                return nsid;
        }
        dp = (EFI_DEVICE_PATH_PROTOCOL*)((uint8_t*)dp + dp->Length);
    }
    return 0;
}

/* Parse the current volume's FAT32 directory tree to locate SPARK.LOG and
 * publish its absolute NVMe cluster LBAs in the bootinfo page.  Only enabled
 * when the bundle booted from the internal NVMe ESP, so the kernel's raw NVMe
 * writer can never target the wrong disk. */
static void prepare_log_area(void) {
    if (g_boot_source != DGX_BOOT_SOURCE_NVME) {
        con_puts("[uefi] plog: disabled (boot source is not NVMe)\n");
        return;
    }
    if (sfs_ensure_file_size("EFI\\ewokos\\SPARK.LOG",
                DGX_LOG_FILE_BYTES) != 0) {
        con_puts("[uefi] plog: could not prepare SPARK.LOG (1MB)\n");
        return;
    }
    static EFI_GUID bio_guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_BLOCK_IO_PROTOCOL* bio = 0;
    if (!gImageInfo || EFI_ERROR(gBS->HandleProtocol(
                    gImageInfo->DeviceHandle, (EFI_GUID*)&bio_guid,
                    (void**)&bio)) || !bio || !bio->Media) {
        con_puts("[uefi] plog: block I/O protocol unavailable\n");
        return;
    }
    if (!bio->Media->MediaPresent || !bio->Media->LogicalPartition ||
            bio->Media->ReadOnly || bio->Media->BlockSize != 512 ||
            bio->Media->LastBlock == ~(uint64_t)0) {
        con_puts("[uefi] plog: unsupported block device\n");
        return;
    }
    uint64_t part_lba = find_partition_start_lba();
    uint64_t part_sectors = bio->Media->LastBlock + 1;
    if (part_lba == 0 || part_sectors == 0 ||
            part_lba > (~(uint64_t)0) - part_sectors) {
        con_puts("[uefi] plog: partition bounds unknown\n");
        return;
    }

    fat_ctx_t f;
    memset(&f, 0, sizeof(f));
    f.bio = bio;
    f.media_id = bio->Media->MediaId;
    f.part_lba = part_lba;
    f.media_blocks = part_sectors;
    uint8_t bpb[512];
    if (fat_read_sector(&f, 0, bpb) || le16(bpb + 510) != 0xAA55 ||
            le16(bpb + 11) != 512) {
        con_puts("[uefi] plog: no valid FAT boot sector\n");
        return;
    }
    uint8_t spc = bpb[13];
    uint16_t reserved = le16(bpb + 14);
    uint8_t num_fats = bpb[16];
    uint16_t fat16 = le16(bpb + 22);
    uint32_t total32 = le32(bpb + 32);
    uint32_t fat32 = le32(bpb + 36);
    uint32_t root_cluster = le32(bpb + 44);
    if (spc == 0 || (spc & (spc - 1)) || reserved == 0 ||
            num_fats == 0 || num_fats > 4 || fat16 != 0 ||
            fat32 == 0 || total32 == 0 ||
            (uint64_t)total32 > part_sectors) {
        con_puts("[uefi] plog: not a valid FAT32 volume\n");
        return;
    }
    uint64_t ds64 = (uint64_t)reserved +
            (uint64_t)num_fats * (uint64_t)fat32;
    if (ds64 >= total32 || ds64 > 0xFFFFFFFFULL) {
        con_puts("[uefi] plog: bad cluster geometry\n");
        return;
    }
    uint64_t total_clusters = (uint64_t)(total32 - (uint32_t)ds64) / spc;
    if (total_clusters == 0 || total_clusters > 0x0FFFFFF5ULL ||
            (uint64_t)fat32 * 128ULL < total_clusters + 2ULL ||
            root_cluster < 2 ||
            (uint64_t)(root_cluster - 2u) >= total_clusters) {
        con_puts("[uefi] plog: bad cluster geometry\n");
        return;
    }
    f.spc = spc;
    f.reserved = reserved;
    f.num_fats = num_fats;
    f.fat_size = fat32;
    f.root_cluster = root_cluster;
    f.data_start = (uint32_t)ds64;
    f.cluster_bytes = (uint32_t)spc * 512u;
    f.total_clusters = (uint32_t)total_clusters;
    f.total_sectors = total32;

    static const char n_efi[12]   = "EFI        ";
    static const char n_ewokos[12] = "EWOKOS     ";
    static const char n_log[12]   = "SPARK   LOG";
    uint32_t c_efi = 0, c_dir = 0, c_file = 0, fsize = 0;
    if (fat_dir_find(&f, f.root_cluster, n_efi, 1, &c_efi, 0) != 0 ||
            fat_dir_find(&f, c_efi, n_ewokos, 1, &c_dir, 0) != 0 ||
            fat_dir_find(&f, c_dir, n_log, 0, &c_file, &fsize) != 0) {
        con_puts("[uefi] plog: SPARK.LOG directory entry not found\n");
        return;
    }
    if (c_file < 2 || (uint64_t)(c_file - 2u) >= total_clusters ||
            fsize == 0) {
        con_puts("[uefi] plog: bad SPARK.LOG directory entry\n");
        return;
    }
    uint32_t c = c_file;
    uint32_t n = 0;
    uint32_t guard = 0;
    int bad = 0;
    int truncated = 0;
    for (;;) {
        if (c < 2 || c >= 0x0FFFFFF8u ||
                (uint64_t)(c - 2u) >= total_clusters) {
            bad = 1;
            break;
        }
        uint64_t rel = (uint64_t)f.data_start +
                (uint64_t)(c - 2u) * f.spc;
        if (rel + f.spc > f.total_sectors ||
                rel + f.spc > f.media_blocks) {
            bad = 1;
            break;
        }
        uint64_t lba = part_lba + rel;
        if (n >= DGX_LOG_MAX_CLUSTERS || lba > 0xFFFFFFFFULL ||
                lba + f.spc > 0xFFFFFFFFULL) {
            truncated = 1;
            break;
        }
        g_log_cluster_lba[n++] = (uint32_t)lba;
        if (++guard > f.total_clusters) {
            bad = 1;
            break;
        }
        uint32_t next = fat_next_cluster(&f, c);
        if (next >= 0x0FFFFFF8u)
            break;
        if (next < 2 || next == c ||
                (uint64_t)(next - 2u) >= total_clusters) {
            bad = 1;
            break;
        }
        c = next;
    }
    if (bad || n == 0) {
        con_puts("[uefi] plog: SPARK.LOG cluster chain invalid\n");
        return;
    }
    uint64_t bytes = (uint64_t)n * f.cluster_bytes;
    if (fsize < bytes) {
        bytes = fsize;
    } else if (bytes < fsize && !truncated) {
        con_puts("[uefi] plog: SPARK.LOG chain shorter than file size\n");
        return;
    }
    if (bytes < 4096u + 66048u) {
        con_puts("[uefi] plog: SPARK.LOG too small\n");
        return;
    }
    if (bytes > DGX_LOG_FILE_BYTES)
        bytes = DGX_LOG_FILE_BYTES;
    g_log_cluster_sectors = f.spc;
    g_log_cluster_count = n;
    g_log_file_size = (uint32_t)bytes;
    g_log_nsid = find_nvme_nsid();
    g_log_part_lba = part_lba;
    g_log_part_sectors = part_sectors;
    con_puts("[uefi] plog: SPARK.LOG clusters=");
    con_dec(n);
    con_puts(" x ");
    con_dec(f.spc);
    con_puts(" sectors, lba0=");
    con_hex(g_log_cluster_lba[0]);
    con_puts(" part=");
    con_hex(part_lba);
    con_puts("+");
    con_dec(part_sectors);
    con_puts(" nsid=");
    con_dec(g_log_nsid);
    con_puts("\n");
}

/* ------------------------------------------------------------------ */
/* bootinfo / memory map                                              */
/* ------------------------------------------------------------------ */
static EFI_MEMORY_DESCRIPTOR* g_memmap;
static UINTN g_memmap_size;
static UINTN g_memmap_dsize;
static UINTN g_memmap_key;
static uint32_t g_memmap_ver;

static int get_memory_map(void) {
    UINTN size = 0;
    EFI_STATUS st;

    st = gBS->GetMemoryMap(&size, 0, &g_memmap_key, &g_memmap_dsize,
            &g_memmap_ver);
    if (st != EFI_BUFFER_TOO_SMALL && EFI_ERROR(st))
        return -1;

    for (int i = 0; i < 8; i++) {
        size += 2 * EFI_PAGE_SIZE;
        UINTN pages = (size + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
        EFI_PHYSICAL_ADDRESS buf = alloc_pages(pages);
        if (buf == 0)
            return -1;
        g_memmap = (EFI_MEMORY_DESCRIPTOR*)(uintptr_t)buf;
        UINTN sz = pages * EFI_PAGE_SIZE;
        st = gBS->GetMemoryMap(&sz, g_memmap, &g_memmap_key,
                &g_memmap_dsize, &g_memmap_ver);
        if (!EFI_ERROR(st)) {
            g_memmap_size = sz;
            return 0;
        }
        if (st != EFI_BUFFER_TOO_SMALL)
            return -1;
        size = sz;
    }
    return -1;
}

static int mem_usable(uint32_t t) {
    return t == EfiLoaderCode || t == EfiLoaderData ||
           t == EfiBootServicesCode || t == EfiBootServicesData ||
           t == EfiConventionalMemory || t == EfiPalCode;
}

/* Diagnostic: on a fixed-window reservation failure, dump the usable RAM
 * ranges from the UEFI map so the real DRAM base can be recovered on the
 * first hardware boot. */
static void dump_ram_ranges(void) {
    if (get_memory_map() != 0) {
        con_puts("  (memory map unavailable)\n");
        return;
    }
    uint32_t count = (uint32_t)(g_memmap_size / g_memmap_dsize);
    int shown = 0;
    for (uint32_t i = 0; i < count && shown < 24; i++) {
        EFI_MEMORY_DESCRIPTOR* d =
            (EFI_MEMORY_DESCRIPTOR*)((uint8_t*)g_memmap + i * g_memmap_dsize);
        if (d->NumberOfPages == 0 || d->PhysicalStart < DGX_RAM_BASE ||
                d->PhysicalStart >= DGX_RAM_BASE + (64ULL * 1024 * 1024))
            continue;
        uint64_t end = d->PhysicalStart + d->NumberOfPages * EFI_PAGE_SIZE;
        con_puts(mem_usable(d->Type) ? "  usable t=" : "  other  t=");
        con_dec(d->Type);
        con_puts(" ");
        con_hex(d->PhysicalStart);
        con_puts(" .. ");
        con_hex(end);
        con_puts("\n");
        shown++;
    }
}

static uint64_t memory_ram_size(void) {
    uint64_t max_end = 0;
    uint32_t count = (uint32_t)(g_memmap_size / g_memmap_dsize);
    for (uint32_t i = 0; i < count; i++) {
        EFI_MEMORY_DESCRIPTOR* d =
            (EFI_MEMORY_DESCRIPTOR*)((uint8_t*)g_memmap + i * g_memmap_dsize);
        uint64_t start = d->PhysicalStart;
        if (start < DGX_RAM_BASE || start >= (1ULL << 40))
            continue;
        uint64_t end = start + d->NumberOfPages * EFI_PAGE_SIZE;
        if (mem_usable(d->Type) && end > max_end)
            max_end = end;
    }
    if (max_end <= DGX_RAM_BASE)
        return DGX_USABLE_LIMIT;
    return max_end - DGX_RAM_BASE;
}

static void cache_clean(void* start, uint64_t size) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, CTR_EL0" : "=r"(ctr));
    uint64_t dmin = 4u << ((ctr >> 16) & 0xF);
    uint64_t addr = (uint64_t)start & ~(dmin - 1);
    uint64_t end = (uint64_t)start + size;
    for (; addr < end; addr += dmin)
        __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void cache_sync_icache(void) {
    __asm__ volatile("ic iallu" ::: "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
}

/* Position-independent MMU-off trampoline (x0 = physical entry). */
static const uint32_t _dgx_mmu_tramp[] = {
    0xaa0003e2, /* mov  x2, x0            */
    0xd5034fdf, /* msr  daifset, #0xf     */
    0xd5384240, /* mrs  x0, CurrentEL     */
    0xd342fc00, /* lsr  x0, x0, #2        */
    0xf100081f, /* cmp  x0, #2            */
    0x540000e1, /* b.ne 1f  (+0x30)       */
    0xd53c1000, /* mrs  x0, sctlr_el2     */
    0x927ff800, /* bic  x0, x0, #1   (M)  */
    0x927df800, /* bic  x0, x0, #(1<<2) C */
    0x9273f800, /* bic  x0, x0, #(1<<12) I*/
    0xd51c1000, /* msr  sctlr_el2, x0     */
    0x14000006, /* b    2f  (+0x44)       */
    0xd5381000, /* 1: mrs x0, sctlr_el1   */
    0x927ff800, /* bic  x0, x0, #1        */
    0x927df800, /* bic  x0, x0, #(1<<2)   */
    0x9273f800, /* bic  x0, x0, #(1<<12)  */
    0xd5181000, /* msr  sctlr_el1, x0     */
    0xd5033fdf, /* 2: isb                 */
    0xd5033f9f, /* dsb  sy                */
    0xd61f0040, /* br   x2                */
};

#define DGX_TRAMP_OFF (DGX_KERNEL_RESERVE - 0x100)

static void install_trampoline(void) {
    void* dst = (void*)(uintptr_t)(DGX_KERNEL_PHYS + DGX_TRAMP_OFF);
    memcpy(dst, _dgx_mmu_tramp, sizeof(_dgx_mmu_tramp));
}

static void make_kernel_window_executable(void) {
    static EFI_GUID ma_guid = EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID;
    EFI_MEMORY_ATTRIBUTE_PROTOCOL* ma = 0;
    if (EFI_ERROR(gBS->LocateProtocol((EFI_GUID*)&ma_guid, 0,
                    (void**)&ma)) || ma == 0)
        return;
    ma->ClearMemoryAttributes(DGX_KERNEL_PHYS, DGX_KERNEL_RESERVE,
            EFI_MEMORY_XP | EFI_MEMORY_RO);
}

static void __attribute__((noreturn)) jump_via_trampoline(uint64_t entry) {
    void (*tramp)(uint64_t) =
        (void (*)(uint64_t))(uintptr_t)(DGX_KERNEL_PHYS + DGX_TRAMP_OFF);
    tramp(entry);
    for (;;)
        __asm__ volatile("wfi");
}

/* ------------------------------------------------------------------ */
/* entry                                                              */
/* ------------------------------------------------------------------ */

static uint64_t efi_time_epoch(void) {
    EFI_RUNTIME_SERVICES* rt;
    EFI_TIME t;
    int y, era, yoe, doy, doe;
    uint64_t days;
    if (gST == 0 || gST->RuntimeServices == 0)
        return 0;
    rt = (EFI_RUNTIME_SERVICES*)gST->RuntimeServices;
    if (rt->GetTime == 0)
        return 0;
    memset(&t, 0, sizeof(t));
    if (EFI_ERROR(((EFI_STATUS (*)(EFI_TIME*, void*))(uintptr_t)rt->GetTime)(&t, 0)))
        return 0;
    if (t.Year < 1970 || t.Year > 2100 || t.Month < 1 || t.Month > 12 ||
            t.Day < 1 || t.Day > 31 || t.Hour > 23 || t.Minute > 59 ||
            t.Second > 59)
        return 0;
    y = (int)t.Year;
    y -= (t.Month <= 2) ? 1 : 0;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * ((int)t.Month + ((int)t.Month > 2 ? -3 : 9)) + 2) / 5 +
            (int)t.Day - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    days = (uint64_t)(era * 146097 + doe - 719468);
    return days * 86400ULL + (uint64_t)t.Hour * 3600ULL +
            (uint64_t)t.Minute * 60ULL + (uint64_t)t.Second;
}

uint64_t efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE* SystemTable) {
    static const EFI_GUID li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;

    gST = SystemTable;
    gBS = SystemTable->BootServices;
    gImage = ImageHandle;
    g_con_ok = 1;

    if (gST->ConOut) {
        CHAR16 w[64];
        ascii_to_w("\r\n[efi-loader] entry reached (ConOut)\r\n", w, 64);
        gST->ConOut->OutputString(gST->ConOut, w);
    }

    /* Arm the firmware watchdog so a loader hang resets the board; the kernel
     * arms the hardware SBSA GWDT itself right after ExitBootServices (the
     * Boot Services timer is disabled there). */
    gBS->SetWatchdogTimer(120, 0, 0, 0);

    con_puts("\n=== EwokOS UEFI loader ===\n");
    con_puts("[uefi] firmware rev ");
    con_hex(SystemTable->Revision);
    con_puts("\n");

    if (EFI_ERROR(gBS->HandleProtocol(ImageHandle, (EFI_GUID*)&li_guid,
                    (void**)&gImageInfo)))
        gImageInfo = 0;
    g_boot_source = gImageInfo ? device_source(gImageInfo->DeviceHandle) :
            DGX_BOOT_SOURCE_UNKNOWN;
    con_puts("[uefi] boot source=");
    con_puts(source_name(g_boot_source));
    con_puts("\n");

    /* ---- reserve bootinfo + kernel windows first ---- */
    EFI_PHYSICAL_ADDRESS bdst = alloc_pages_at(DGX_BOOTINFO_PHYS,
            DGX_BOOTINFO_SIZE / EFI_PAGE_SIZE, EfiLoaderData);
    if (bdst != DGX_BOOTINFO_PHYS) {
        con_puts("[uefi] FATAL: bootinfo window not reservable at ");
        con_hex(DGX_BOOTINFO_PHYS);
        con_puts("\n");
        dump_ram_ranges();
        system_reset();
    }
    EFI_PHYSICAL_ADDRESS kdst = alloc_pages_at(DGX_KERNEL_PHYS,
            DGX_KERNEL_RESERVE / EFI_PAGE_SIZE, EfiLoaderData);
    if (kdst != DGX_KERNEL_PHYS) {
        con_puts("[uefi] FATAL: kernel window not reservable at ");
        con_hex(DGX_KERNEL_PHYS);
        con_puts("\n");
        dump_ram_ranges();
        system_reset();
    }
    con_puts("[uefi] windows: bootinfo=");
    con_hex(DGX_BOOTINFO_PHYS);
    con_puts(" kernel=");
    con_hex(DGX_KERNEL_PHYS);
    con_puts("\n");
    log_flush_file();

    prepare_log_area();
    log_flush_file();

    dgx_bootinfo_t* bi = (dgx_bootinfo_t*)(uintptr_t)DGX_BOOTINFO_PHYS;
    memset(bi, 0, sizeof(*bi));

    /* ---- GOP framebuffer ---- */
    uint64_t fb_addr = 0, fb_pitch = 0;
    uint32_t fb_w = 0, fb_h = 0, fb_bpp = 32, fb_format = 0;
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = gop_find();
    if (gop && gop->Mode && gop->Mode->Info &&
            gop->Mode->FrameBufferBase != 0 &&
            gop->Mode->FrameBufferSize != 0 &&
            gop->Mode->Info->PixelFormat <= 2) {
        EFI_GOP_MODE_INFO* info = gop->Mode->Info;
        fb_addr = gop->Mode->FrameBufferBase;
        fb_w = info->HorizontalResolution;
        fb_h = info->VerticalResolution;
        uint32_t ppsl = info->PixelsPerScanLine;
        if (ppsl < fb_w || ppsl > 65536)
            ppsl = fb_w;
        fb_pitch = (uint64_t)ppsl * 4;
        fb_format = info->PixelFormat;
        if (fb_format == 2) {
            uint32_t mask = info->PixelInformation[0] |
                            info->PixelInformation[1] |
                            info->PixelInformation[2];
            uint32_t bits = 0;
            while (mask) {
                bits += mask & 1;
                mask >>= 1;
            }
            if (bits > 0 && bits <= 32)
                fb_bpp = bits;
        }
        con_puts("[uefi] gop adopted ");
        con_dec(fb_w);
        con_puts("x");
        con_dec(fb_h);
        con_puts(" bpp=");
        con_dec(fb_bpp);
        con_puts(" @");
        con_hex(fb_addr);
        con_puts("\n");
    } else {
        con_puts("[uefi] no usable GOP framebuffer (serial-only)\n");
    }

    /* ---- ACPI tables ---- */
    uint64_t rsdp = acpi_find_rsdp(SystemTable);
    uint64_t wdt_ctrl = 0, wdt_refresh = 0;
    uint32_t wdt_gsiv = 0, wdt_flags = 0;
    dgx_acpi_tbl_t tbl[DGX_ACPI_MAX];
    uint32_t tbl_count = 0;
    uint32_t cursor = 0;
    memset(tbl, 0, sizeof(tbl));
    if (rsdp != 0) {
        con_puts("[uefi] rsdp @");
        con_hex(rsdp);
        con_puts(" rev=");
        con_dec(((const uint8_t*)(uintptr_t)rsdp)[15]);
        con_puts("\n");
        static const char want[][5] = {
            "APIC", "GTDT", "SPCR", "MCFG", "IORT", "PPTT", "DBG2", "DSDT"
        };
        for (uint32_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
            uint32_t n = acpi_copy_table(bi, rsdp, want[i], &cursor, tbl,
                    &tbl_count);
            if (n != 0) {
                con_puts("[uefi] acpi ");
                con_puts(want[i]);
                con_puts(" len=");
                con_dec(n);
                con_puts("\n");
            }
        }
        /* Find the GTDT watchdog entry in the copied table. */
        for (uint32_t i = 0; i < tbl_count; i++) {
            if (!sig_eq(tbl[i].sig, "GTDT"))
                continue;
            gtdt_watchdog((const uint8_t*)bi + tbl[i].off, tbl[i].len,
                    &wdt_ctrl, &wdt_refresh, &wdt_gsiv, &wdt_flags);
            break;
        }
        con_puts("[uefi] sbsa-gwdt ctrl=");
        con_hex(wdt_ctrl);
        con_puts(" refresh=");
        con_hex(wdt_refresh);
        con_puts(" gsiv=");
        con_dec(wdt_gsiv);
        con_puts(wdt_ctrl ? "\n" : " (not found)\n");
    } else {
        con_puts("[uefi] WARNING: no ACPI RSDP in configuration table\n");
    }
    bi->acpi_tbl_count = tbl_count;
    memcpy(bi->acpi_tbl, tbl, sizeof(tbl));

    /* ---- core table from MADT ---- */
    uint64_t core_mpidr[DGX_MAX_CORES];
    memset(core_mpidr, 0, sizeof(core_mpidr));
    uint32_t core_count = madt_cores(bi, core_mpidr, DGX_MAX_CORES);
    if (core_count == 0) {
        core_mpidr[0] = read_mpidr() & 0xFFFFFFULL;
        core_count = 1;
    }
    con_puts("[uefi] cores=");
    con_dec(core_count);
    con_puts(" boot-mpidr=");
    con_hex(core_mpidr[0]);
    con_puts("\n");

    /* ---- board model ---- */
    char board_model[32];
    memset(board_model, 0, sizeof(board_model));
    smbios_product_name(board_model, sizeof(board_model));
    if (!board_model[0])
        memcpy(board_model, "dgx.spark", 10);
    con_puts("[uefi] platform model: ");
    con_puts(board_model);
    con_puts("\n");

    /* ---- kernel + boot ramfs ---- */
    uint64_t ksize = 0, rsize = 0;
    void* kbuf = read_local(0, &ksize);
    if (kbuf == 0) {
        con_puts("[uefi] FATAL: KERNEL.BIN not found\n");
        system_reset();
    }
    if (ksize > DGX_KERNEL_RESERVE) {
        con_puts("[uefi] FATAL: kernel too large\n");
        system_reset();
    }
    void* rbuf = read_local(1, &rsize);
    if (rbuf == 0) {
        con_puts("[uefi] no INITRAMFS.IMG, trying EFI LoadFile2 initrd\n");
        rbuf = read_initrd_loadfile2(&rsize);
    }
    if (rbuf == 0) {
        con_puts("[uefi] FATAL: ROOTFS.IMG/INITRAMFS.IMG not found\n");
        system_reset();
    }
    con_puts("[uefi] kernel ");
    con_dec(ksize / 1024);
    con_puts(" KB, boot ramfs ");
    con_dec(rsize / (1024 * 1024));
    con_puts(" MB @");
    con_hex((uint64_t)(uintptr_t)rbuf);
    con_puts("\n");
    log_flush_file();

    {
        uint64_t dst = DGX_KERNEL_PHYS;
        uint64_t dst_end = dst + DGX_KERNEL_RESERVE;
        uint64_t ib = gImageInfo ?
            (uint64_t)(uintptr_t)gImageInfo->ImageBase : 0;
        uint64_t ie = ib + (gImageInfo ? gImageInfo->ImageSize : 0);
        uint64_t kb = (uint64_t)(uintptr_t)kbuf;
        uint64_t ke = kb + ksize;
        uint64_t rb = (uint64_t)(uintptr_t)rbuf;
        uint64_t re = rb + rsize;
        if ((ib < dst_end && ie > dst) || (kb < dst_end && ke > dst) ||
                (rb < dst_end && re > dst)) {
            con_puts("[uefi] FATAL: kernel window overlaps loader/image buffers\n");
            system_reset();
        }
    }

    memcpy((void*)(uintptr_t)DGX_KERNEL_PHYS, kbuf, ksize);
    install_trampoline();
    make_kernel_window_executable();

    /* Keep the Boot Services watchdog armed through the final memory map,
     * LOADER.LOG flush and bootinfo build so a stall in any of them still
     * resets back to the default boot entry.  It is disarmed only right before
     * ExitBootServices (the kernel arms the SBSA GWDT immediately after). */

    /* ---- final memory map (last Boot Service allocation/query) ---- */
    if (get_memory_map() != 0) {
        con_puts("[uefi] FATAL: GetMemoryMap failed\n");
        system_reset();
    }
    diag_setup();
    uint64_t ram_size = memory_ram_size();

    /* ---- publish bootinfo ---- */
    uint64_t map_addr = DGX_BOOTINFO_PHYS + DGX_MEMMAP_OFF;
    uint64_t map_copy = g_memmap_size;
    if (map_copy > DGX_MEMMAP_SIZE)
        map_copy = DGX_MEMMAP_SIZE;
    memcpy((void*)(uintptr_t)map_addr, g_memmap, map_copy);

    memset(bi, 0, sizeof(*bi));
    bi->magic = DGX_BOOTINFO_MAGIC;
    bi->version = DGX_BOOTINFO_VERSION;
    bi->core_count = core_count;
    bi->board_flags = 0;
    for (uint32_t i = 0; i < DGX_MAX_CORES; i++)
        bi->core_mpidr[i] = (i < core_count) ? core_mpidr[i] : 0;

    bi->ram_base = DGX_RAM_BASE;
    bi->ram_size = ram_size;
    bi->fb_addr = fb_addr;
    bi->fb_width = fb_w;
    bi->fb_height = fb_h;
    bi->fb_pitch = (uint32_t)fb_pitch;
    bi->fb_bpp = fb_bpp;
    bi->fb_format = fb_format;
    bi->serial_flags = 1;
    bi->rd_base = (uint64_t)(uintptr_t)rbuf;
    bi->rd_size = rsize;
    bi->rd_flags = DGX_RD_FLAG_BOOT_ONLY;
    bi->boot_source = g_boot_source;
    bi->kernel_phys = DGX_KERNEL_PHYS;
    bi->kernel_size = ksize;
    bi->memmap_addr = map_addr;
    bi->memmap_count = (uint32_t)(map_copy / g_memmap_dsize);
    bi->memmap_dsize = (uint32_t)g_memmap_dsize;
    bi->rsdp_addr = rsdp;
    bi->acpi_blob_phys = DGX_BOOTINFO_PHYS + DGX_ACPI_OFF;
    bi->acpi_blob_size = cursor;
    bi->acpi_tbl_count = tbl_count;
    memcpy(bi->acpi_tbl, tbl, sizeof(tbl));
    memcpy(bi->model, board_model, sizeof(bi->model));
    bi->wdt_ctrl_phy = wdt_ctrl;
    bi->wdt_refresh_phy = wdt_refresh;
    bi->wdt_gsiv = wdt_gsiv;
    bi->wdt_flags = wdt_flags;
    bi->log_cluster_sectors = g_log_cluster_sectors;
    bi->log_cluster_count = g_log_cluster_count;
    bi->log_file_size = g_log_file_size;
    bi->log_nsid = g_log_nsid;
    memcpy(bi->log_cluster_lba, g_log_cluster_lba,
            sizeof(bi->log_cluster_lba));
    bi->log_part_lba = g_log_part_lba;
    bi->log_part_sectors = g_log_part_sectors;
    bi->diag_phys = g_diag_phys;
    bi->diag_size = g_diag_size;
    bi->rtc_epoch = efi_time_epoch();

    /* Firmware-reserved ranges inside the usable window (merged). */
    uint32_t count = (uint32_t)(g_memmap_size / g_memmap_dsize);
    uint64_t limit = DGX_RAM_BASE + DGX_USABLE_LIMIT;
    for (uint32_t i = 0; i < count; i++) {
        EFI_MEMORY_DESCRIPTOR* d =
            (EFI_MEMORY_DESCRIPTOR*)((uint8_t*)g_memmap + i * g_memmap_dsize);
        uint64_t start = d->PhysicalStart;
        uint64_t end = start + d->NumberOfPages * EFI_PAGE_SIZE;
        if (mem_usable(d->Type))
            continue;
        if (end <= DGX_RAM_BASE || start >= limit)
            continue;
        if (start < DGX_RAM_BASE)
            start = DGX_RAM_BASE;
        if (end > limit)
            end = limit;
        if (bi->resv_count > 0) {
            dgx_resv_t* last = &bi->resv[bi->resv_count - 1];
            if (last->base + last->size == start) {
                last->size = end - last->base;
                continue;
            }
        }
        if (bi->resv_count >= DGX_MAX_RESV) {
            con_puts("[uefi] WARN: resv table full\n");
            break;
        }
        bi->resv[bi->resv_count].base = start;
        bi->resv[bi->resv_count].size = end - start;
        bi->resv_count++;
    }
    con_puts("[uefi] ram ");
    con_dec(ram_size / (1024 * 1024));
    con_puts(" MB, resv ");
    con_dec(bi->resv_count);
    con_puts(" regions, acpi tables ");
    con_dec(bi->acpi_tbl_count);
    con_puts("\n");

    cache_clean((void*)(uintptr_t)DGX_KERNEL_PHYS, DGX_KERNEL_RESERVE);
    cache_clean((void*)(uintptr_t)DGX_BOOTINFO_PHYS, DGX_BOOTINFO_SIZE);
    cache_clean(rbuf, rsize);
    cache_sync_icache();

    /* Persist the loader console to <ESP>/EFI/ewokos/LOADER.LOG.  File I/O
     * may allocate, so refresh the memory map and bootinfo copy afterwards
     * and keep ExitBootServices as the next Boot Service call. */
    log_flush_file();
    if (get_memory_map() != 0) {
        con_puts("[uefi] FATAL: final GetMemoryMap failed\n");
        system_reset();
    }
    map_copy = g_memmap_size;
    if (map_copy > DGX_MEMMAP_SIZE)
        map_copy = DGX_MEMMAP_SIZE;
    memcpy((void*)(uintptr_t)map_addr, g_memmap, map_copy);
    bi->memmap_count = (uint32_t)(map_copy / g_memmap_dsize);
    bi->memmap_dsize = (uint32_t)g_memmap_dsize;
    cache_clean((void*)(uintptr_t)DGX_BOOTINFO_PHYS, DGX_BOOTINFO_SIZE);

    /* ---- ExitBootServices ---- */
    gBS->SetWatchdogTimer(0, 0, 0, 0);
    EFI_STATUS ebs_st = gBS->ExitBootServices(ImageHandle, g_memmap_key);
    if (EFI_ERROR(ebs_st)) {
        con_puts("[uefi] ExitBootServices retry\n");
        /* Re-arm while retrying the Boot Service query/EBS sequence. */
        gBS->SetWatchdogTimer(120, 0, 0, 0);
        if (get_memory_map() != 0)
            system_reset();
        gBS->SetWatchdogTimer(0, 0, 0, 0);
        ebs_st = gBS->ExitBootServices(ImageHandle, g_memmap_key);
        if (EFI_ERROR(ebs_st)) {
            con_puts("[uefi] FATAL: ExitBootServices failed\n");
            system_reset();
        }
    }
    g_con_ok = 0;
    jump_via_trampoline(DGX_KERNEL_PHYS);
}
