#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/kernel_tic.h>
#include <bsp/bsp_nvme.h>
#include <dgx_diag.h>

int main(int argc, char** argv) {
    if (argc > 1 && argv[1] != NULL) {
        int delay = atoi(argv[1]);
        if (delay > 0)
            sleep((unsigned)delay);
    }
    if (bsp_nvme_init() != 0) {
        dgx_out("nvbench: nvme init failed\n");
        return 1;
    }
    uint32_t bs = bsp_nvme_get_block_size();
    uint64_t nsectors = bsp_nvme_get_block_count();
    if (bs != 512 || nsectors < (1ULL << 20)) {
        dgx_out("nvbench: unsupported geometry bs=%u sectors=%llu\n",
                (unsigned)bs, (unsigned long long)nsectors);
        return 1;
    }
    const uint32_t chunks_sectors = 128; /* 64 KiB */
    const uint32_t total_chunks = 512;   /* 32 MiB */
    uint8_t* buf = (uint8_t*)malloc(chunks_sectors * bs);
    if (buf == NULL) {
        dgx_out("nvbench: alloc failed\n");
        return 1;
    }
    uint64_t t0 = 0, t1 = 0;
    int ok = 0;
    kernel_tic_nsec(&t0);
    for (uint32_t i = 0; i < total_chunks; i++) {
        if (bsp_nvme_read((uint64_t)i * chunks_sectors, buf,
                    chunks_sectors) != (int32_t)chunks_sectors)
            break;
        ok++;
    }
    kernel_tic_nsec(&t1);
    uint64_t bytes = (uint64_t)ok * chunks_sectors * bs;
    uint64_t us = (t1 > t0) ? (t1 - t0) / 1000ULL : 1;
    uint64_t mibs = bytes * 1000000ULL / (us * 1048576ULL);
    dgx_out("nvbench: seq chunks=%u bytes=%llu us=%llu mib_s=%llu us_per_64k=%llu\n",
            ok, (unsigned long long)bytes, (unsigned long long)us,
            (unsigned long long)mibs, (unsigned long long)(us / (ok ? ok : 1)));

    const uint32_t small_count = 1024; /* 4 MiB in 4 KiB reads */
    kernel_tic_nsec(&t0);
    uint32_t sok = 0;
    for (uint32_t i = 0; i < small_count; i++) {
        if (bsp_nvme_read((uint64_t)i * 8u, buf, 8u) != 8)
            break;
        sok++;
    }
    kernel_tic_nsec(&t1);
    uint64_t sus = (t1 > t0) ? (t1 - t0) / 1000ULL : 1;
    dgx_out("nvbench: 4k count=%u us=%llu us_per_4k=%llu mib_s=%llu\n",
            sok, (unsigned long long)sus,
            (unsigned long long)(sus / (sok ? sok : 1)),
            (unsigned long long)((uint64_t)sok * 4096ULL * 1000000ULL /
                (sus * 1048576ULL)));
    free(buf);
    dgx_out("nvbench: done ok=%d\n", ok == (int)total_chunks);
    return (ok == (int)total_chunks) ? 0 : 1;
}
