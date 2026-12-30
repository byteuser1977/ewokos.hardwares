#ifndef BSP_SART_H
#define BSP_SART_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Apple T8132 SART (Apple T6000 SART v3): physical-address allow list for
 * the ANS2 NVMe co-processor and its RTKit shared memory. */
int bsp_sart_init(void);
bool bsp_sart_add_allowed_region(uint64_t paddr, size_t size);
bool bsp_sart_remove_allowed_region(uint64_t paddr, size_t size);

#endif
