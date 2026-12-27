#ifndef __ARCH_BCM283X_PCIE_H
#define __ARCH_BCM283X_PCIE_H

/*
 * BCM2711 (Raspberry Pi 4 / CM4) PCIe root complex bring-up, userspace.
 *
 * The Pi 4's four type-A USB ports hang off the VL805 xHCI controller on
 * PCIe; this driver configures the RC enough to enumerate that endpoint:
 * bridge/perst reset, inbound and outbound windows, config-space access
 * and BAR0 assignment. It is polled and interrupt-free, matching the
 * rest of the userland USB stack.
 */

#include <stdint.h>
#include <stdbool.h>
#include <ewoksys/ewokdef.h>

#define BCM2711_PCIE_RC_PHY        0xfd500000ULL
#define BCM2711_PCIE_RC_SIZE       0x10000u
#define BCM2711_PCIE_WIN0_CPU      0x600000000ULL   /* CPU physical outbound window */
#define BCM2711_PCIE_WIN0_PCI      0xf8000000ULL    /* matching PCIe address */
#define BCM2711_PCIE_WIN0_SIZE     0x04000000ULL    /* 64MB */
#define BCM2711_PCIE_XHCI_BAR_PCI  0xf8000000u
#define BCM2711_PCIE_XHCI_BAR_SIZE 0x10000u
/* free offsets inside the 128MB MMIO device window above the 32MB peripheral map */
#define BCM2711_PCIE_RC_VA_OFF     0x04000000u
#define BCM2711_PCIE_BAR_VA_OFF    0x04100000u

/* Bring up the RC, wait for link-up, program the root port window and
   assign BAR0 of the first xHCI endpoint found on bus 1.
   inbound_size must be a power of two (the PCIe->CPU DMA viewport).
   Returns 0 when an xHCI endpoint was found and configured. */
int bcm2711_pcie_init(ewokos_addr_t rc_va, uint64_t inbound_size);

bool bcm2711_pcie_link_up(ewokos_addr_t rc_va);

uint32_t bcm2711_pcie_cfg_read32(ewokos_addr_t rc_va, uint32_t bus,
        uint32_t devfn, uint32_t where);
void bcm2711_pcie_cfg_write32(ewokos_addr_t rc_va, uint32_t bus,
        uint32_t devfn, uint32_t where, uint32_t val);

#endif
