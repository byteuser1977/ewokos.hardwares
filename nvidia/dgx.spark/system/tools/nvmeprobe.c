#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <ewoksys/syscall.h>
#include <dgx_spark.h>
#include <bsp/bsp_nvme.h>

/* Read-only NVMe/GPT/ext4 probe; output goes to klog/SPARK.LOG. */
static ewokos_addr_t pctl(uint32_t op, ewokos_addr_t arg, ewokos_addr_t size) {
    return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t* p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void guid_str(const uint8_t* g, char* out) {
    snprintf(out, 40,
        "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        rd32(g), (uint32_t)g[4] | ((uint32_t)g[5] << 8),
        (uint32_t)g[6] | ((uint32_t)g[7] << 8),
        g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    dgx_nvme_info_t info;
    memset(&info, 0, sizeof(info));
    if (pctl(DGX_PLATFORM_NVME_INFO, (ewokos_addr_t)&info, sizeof(info)) != 0) {
        klog("nvmeprobe: NVMe info failed\n");
        return 1;
    }
    klog("nvmeprobe: present=%d sectors=%llu block=%u\n", info.present,
            (unsigned long long)info.sectors, info.block_size);
    if (!info.present || info.sectors == 0)
        return 1;
    if (bsp_nvme_init() != 0) {
        klog("nvmeprobe: bsp_nvme_init failed\n");
        return 1;
    }

    uint8_t* sec = (uint8_t*)malloc(4096);
    if (!sec) return 1;
    memset(sec, 0, 4096);
    if (bsp_nvme_read(0, sec, 1) != 1) {
        klog("nvmeprobe: read LBA0 failed\n");
        free(sec);
        return 1;
    }
    klog("nvmeprobe: LBA0 mbr_sig=%02x%02x\n", sec[510], sec[511]);

    memset(sec, 0, 4096);
    if (bsp_nvme_read(1, sec, 1) != 1 ||
            memcmp(sec, "EFI PART", 8) != 0) {
        klog("nvmeprobe: no GPT header at LBA1\n");
        free(sec);
        return 1;
    }
    uint64_t ent_lba = rd64(sec + 72);
    uint32_t ent_num = rd32(sec + 80);
    uint32_t ent_sz = rd32(sec + 84);
    klog("nvmeprobe: GPT entries=%u size=%u lba=%llu\n", ent_num, ent_sz,
            (unsigned long long)ent_lba);
    if (ent_sz < 128)
        ent_sz = 128;
    if (ent_num > 16)
        ent_num = 16;

    uint8_t* ents = (uint8_t*)malloc(ent_sz * ent_num);
    if (!ents) { free(sec); return 1; }
    memset(ents, 0, ent_sz * ent_num);
    uint32_t sectors = (ent_sz * ent_num + 511u) / 512u;
    if (bsp_nvme_read(ent_lba, ents, sectors) != (int32_t)sectors) {
        klog("nvmeprobe: GPT entries read failed\n");
        free(ents); free(sec);
        return 1;
    }
    uint64_t part2_lba = 0;
    for (uint32_t i = 0; i < ent_num; i++) {
        const uint8_t* e = ents + (uint64_t)i * ent_sz;
        int used = 0;
        for (int k = 0; k < 16; k++)
            if (e[k]) { used = 1; break; }
        if (!used)
            continue;
        char g[40];
        guid_str(e, g);
        uint64_t first = rd64(e + 32);
        uint64_t last = rd64(e + 40);
        klog("nvmeprobe: p%u type=%s first=%llu last=%llu\n", i + 1, g,
                (unsigned long long)first, (unsigned long long)last);
        if (i == 1)
            part2_lba = first;
    }
    free(ents);

    if (part2_lba != 0) {
        memset(sec, 0, 4096);
        if (bsp_nvme_read(part2_lba + 2, sec, 1) == 1) {
            uint16_t magic = (uint16_t)sec[56] | ((uint16_t)sec[57] << 8);
            klog("nvmeprobe: p2 superblock magic=0x%04x %s\n", magic,
                    magic == 0xEF53 ? "ext4 OK" : "not ext4");
        }
    }
    free(sec);
    klog("nvmeprobe: OK\n");
    return 0;
}
