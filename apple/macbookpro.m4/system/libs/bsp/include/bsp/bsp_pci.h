#ifndef APPLE_M4_BSP_PCI_H
#define APPLE_M4_BSP_PCI_H

#include <stdint.h>

typedef struct {
    volatile uint8_t *ecam;
} bsp_pci_t;

typedef struct {
    uint8_t bus;
    uint8_t dev;
    uint8_t fn;
} bsp_pci_loc_t;

/* Map the ACPI/DT ECAM window at va through SYS_MEM_MAP (device memory). */
int bsp_pci_map_ecam(bsp_pci_t *pci, uint64_t ecam_phys, uint64_t va,
        uint32_t size);

/* Test/host attachment to an already mapped or synthetic ECAM buffer. */
void bsp_pci_attach(bsp_pci_t *pci, void *ecam_va);

uint32_t bsp_pci_read32(const bsp_pci_t *pci, unsigned bus, unsigned dev,
        unsigned fn, uint32_t off);
void bsp_pci_write32(const bsp_pci_t *pci, unsigned bus, unsigned dev,
        unsigned fn, uint32_t off, uint32_t val);

/* Locate the first device with the given ID on a bus (fn 0..7). */
int bsp_pci_find(const bsp_pci_t *pci, unsigned bus, uint16_t vendor,
        uint16_t device, bsp_pci_loc_t *out);

/* Locate the first matching device reachable from root bus 0 by walking
 * PCI-to-PCI bridges (only touches buses actually present in ECAM). */
int bsp_pci_find_tree(const bsp_pci_t *pci, uint16_t vendor,
        uint16_t device, bsp_pci_loc_t *out);

/* Decode a 32/64-bit memory BAR address; returns 0 on I/O or unassigned BAR. */
int bsp_pci_bar_addr(const bsp_pci_t *pci, bsp_pci_loc_t loc, unsigned bar,
        uint64_t *addr);

/* Enable memory decode and optionally bus-master DMA in the command reg. */
int bsp_pci_enable(const bsp_pci_t *pci, bsp_pci_loc_t loc, int bus_master);

#endif
