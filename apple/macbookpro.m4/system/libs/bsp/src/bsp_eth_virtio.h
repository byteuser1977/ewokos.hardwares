#ifndef APPLE_M4_BSP_ETH_VIRTIO_H
#define APPLE_M4_BSP_ETH_VIRTIO_H

#include <stdint.h>

/* QEMU virt test backend (selected at runtime when sys_info.mmio.size is the
 * 32MB QEMU window). Keeps the real-hardware tg3/DART path untouched. */
int bsp_eth_virtio_init(void);
int bsp_eth_virtio_read_mac(uint8_t mac[6]);
void bsp_eth_virtio_poll(void);
int bsp_eth_virtio_pending_rx(void);
int bsp_eth_virtio_can_write(void);
int bsp_eth_virtio_read(void *buf, uint32_t size);
int bsp_eth_virtio_write(const void *buf, uint32_t size);
void bsp_eth_virtio_stats(char *buf, uint32_t size);

#endif
