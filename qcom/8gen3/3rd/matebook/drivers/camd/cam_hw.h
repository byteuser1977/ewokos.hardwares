/* SPDX-License-Identifier: GPL-2.0-only */
/* Camera PAs sit below 256 MiB where map_physical() refuses; use map_physical_at() (DEVICE attr) at
 * fixed VAs. */
#ifndef GAOKUN_CAMERA_CAM_HW_H
#define GAOKUN_CAMERA_CAM_HW_H

#include <stdint.h>
#include <stddef.h>

#define CAMCC_PA 0x0ad00000ULL
#define CSIPHY3_PA 0x0ac5c000ULL
#define CSID3_PA 0x0ace4000ULL
#define VFE3_PA 0x0ace0000ULL
#define GCC_PA 0x00100000ULL
#define TLMM_PA 0x0f100000ULL
#define APPS_SMMU_PA 0x15000000ULL
#define RSC_PA 0x18220000ULL
#define CMDDB_PA 0x80860000ULL

#define CAMCC_VA 0x5b000000ULL
#define CSIPHY3_VA 0x5b100000ULL
#define CSID3_VA 0x5b110000ULL
#define VFE3_VA 0x5b120000ULL
#define GCC_VA 0x5b200000ULL
#define TLMM_VA 0x58200000ULL
#define RSC_VA 0x5b300000ULL
#define CMDDB_VA 0x5b400000ULL
#define APPS_SMMU_VA 0x5340000000ULL

#define CAMCC_SIZE 0x20000U
#define CSIPHY3_SIZE 0x2000U
#define CSID3_SIZE 0x1000U
#define VFE3_SIZE 0x4000U
#define GCC_SIZE 0x100000U
#define TLMM_SIZE 0x300000U
#define APPS_SMMU_SIZE 0x100000U
#define RSC_SIZE 0x10000U
#define CMDDB_SIZE 0x20000U

int cam_hw_map(void);

uint32_t cam_rd(uintptr_t base, unsigned offset);
void cam_wr(uintptr_t base, unsigned offset, uint32_t value);
void cam_mb(void);

void cam_delay_us(unsigned us);
/* Monotonic time in microseconds / nanoseconds. */
uint64_t cam_time_us(void);
uint64_t cam_time_ns(void);

/* TLMM GPIO (CTL at pin*0x1000, IO at +4; OE=CTL bit9, OUT=IO bit1, IN=IO bit0). */
void cam_pinmux_gpio(unsigned pin, unsigned pull); /* func 0, drive 2mA */
void cam_pinmux_func(unsigned pin, unsigned func); /* keep pulls/drive */
void cam_gpio_output(unsigned pin, int high);      /* push-pull output */
void cam_gpio_release(unsigned pin, int released); /* open-drain: 1=Hi-Z */
int cam_gpio_level(unsigned pin);

#endif /* GAOKUN_CAMERA_CAM_HW_H */