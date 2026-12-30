#ifndef BSP_USBC_H
#define BSP_USBC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Port index follows bsp_usbpd order: 0 Back-middle (ATC0), 1 Back-left
 * (ATC1), 2 Back-right (ATC3). */
int bsp_usbc_prepare(int port_index, int flipped);
void bsp_usbc_poll(void);
uint32_t bsp_usbc_dwc3_id(int port_index);
uint32_t bsp_usbc_xhci_cap(int port_index);

#ifdef __cplusplus
}
#endif

#endif
