/* bsp_init.c: raspix boots straight from the SD card (no firmware boot
   initramfs hand-off) - implementation of the shared init's bsp_init
   contract.  bsp_init_has_bootfs() returns 0, so init takes the legacy
   direct-SD boot path.  bsp_init_boot_ui() reads the firmware's FAT
   boot partition config.txt so the user can pick xwin or a terminal-only
   console with "ewokos_ui=console" (default: xwin). */
#include <bsp/bsp_init.h>
#include <bsp/bsp_sd.h>
#include <sd/sd.h>
#include <fat32/fat32fs.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

int bsp_init_has_bootfs(void) {
    return 0;
}

uint32_t bsp_init_boot_source(void) {
    return BSP_BOOT_SOURCE_UNKNOWN;
}

const char* bsp_init_driver_dir(void) {
    return "raspix";
}

int bsp_init_early_pcie_owner(void) {
    return 0;
}

const char* bsp_init_serial_driver(void) {
    return "uartd";
}

/* ---- boot UI selection from the FAT boot partition config.txt ---- */

static uint32_t _boot_fat_lba = 0;

static int32_t boot_cfg_read_sector(int32_t sector, void* buf) {
    /* libfat32 callbacks use 0 for success; sd_read_sector returns 512. */
    return sd_read_sector((int32_t)(_boot_fat_lba + (uint32_t)sector), buf) ==
            SECTOR_SIZE ? 0 : -1;
}

static bool ch_eq_ci(char a, char b) {
    if(a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if(b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    return a == b;
}

static bool span_eq_ci(const char* s, int len, const char* lit) {
    int i = 0;
    while(i < len && lit[i] != 0) {
        if(!ch_eq_ci(s[i], lit[i]))
            return false;
        i++;
    }
    return i == len && lit[i] == 0;
}

static bool span_prefix_ci(const char* s, int len, const char* lit) {
    int i = 0;
    while(i < len && lit[i] != 0) {
        if(!ch_eq_ci(s[i], lit[i]))
            return false;
        i++;
    }
    return lit[i] == 0;
}

/* Parse a single config.txt line slice [line, end) into out when it sets
   ewokos_ui=console|terminal|xwin|gui. */
static bool parse_ui_line(const char* line, const char* end, char* out, int out_size) {
    const char* s = line;
    while(s < end && (*s == ' ' || *s == '\t'))
        s++;
    if(s >= end || *s == '#' || *s == ';' || *s == '[')
        return false;

    const char* eq = s;
    while(eq < end && *eq != '=')
        eq++;
    if(eq >= end)
        return false;
    const char* ke = eq;
    while(ke > s && (ke[-1] == ' ' || ke[-1] == '\t'))
        ke--;
    if((ke - s) != 9 || !span_eq_ci(s, 9, "ewokos_ui"))
        return false;

    const char* vs = eq + 1;
    while(vs < end && (*vs == ' ' || *vs == '\t'))
        vs++;
    const char* ve = end;
    while(ve > vs && (ve[-1] == ' ' || ve[-1] == '\t' ||
            ve[-1] == '\r'))
        ve--;
    int vlen = (int)(ve - vs);
    const char* val = NULL;
    if(span_prefix_ci(vs, vlen, "console") || span_prefix_ci(vs, vlen, "terminal"))
        val = "console";
    else if(span_prefix_ci(vs, vlen, "xwin") || span_prefix_ci(vs, vlen, "gui"))
        val = "xwin";
    else
        return false;
    if(out != NULL && out_size > 0) {
        int n = (int)strlen(val);
        if(n >= out_size)
            n = out_size - 1;
        memcpy(out, val, (size_t)n);
        out[n] = 0;
    }
    return true;
}

static int find_fat_partition(void) {
    uint8_t mbr[SECTOR_SIZE];
    if(sd_read_sector(0, mbr) != SECTOR_SIZE)
        return -1;
    if(mbr[510] != 0x55 || mbr[511] != 0xAA)
        return -1;
    for(int i = 0; i < 4; i++) {
        const uint8_t* e = mbr + 446 + i * 16;
        uint8_t type = e[4];
        if(type == 0x0b || type == 0x0c || type == 0x06 || type == 0x0e) {
            _boot_fat_lba = (uint32_t)e[8] | ((uint32_t)e[9] << 8) |
                    ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
            return _boot_fat_lba != 0 ? 0 : -1;
        }
    }
    return -1;
}

int bsp_init_boot_ui(char* val, int val_size) {
    if(val == NULL || val_size <= 0)
        return -1;
    if(bsp_sd_init() != 0)
        return -1;
    if(find_fat_partition() != 0)
        return -1;

    fat32_t fat;
    if(fat32_init(&fat, boot_cfg_read_sector, NULL) != 0)
        return -1;

    int32_t size = 0;
    char* cfg = (char*)fat32_readfile(&fat, "config.txt", &size);
    fat32_quit(&fat);
    if(cfg == NULL || size <= 0) {
        free(cfg);
        return -1;
    }

    /* fat32_readfile returns an exact-size malloc buffer (not NUL-terminated) */
    char* text = (char*)malloc((size_t)size + 1);
    if(text == NULL) {
        free(cfg);
        return -1;
    }
    memcpy(text, cfg, (size_t)size);
    text[size] = 0;
    free(cfg);

    int ret = -1;
    const char* p = text;
    while(*p != 0) {
        const char* line = p;
        while(*p != 0 && *p != '\n')
            p++;
        const char* end = p;
        if(*p == '\n')
            p++;
        if(parse_ui_line(line, end, val, val_size)) {
            ret = 0;
            break;
        }
    }
    free(text);
    return ret;
}
