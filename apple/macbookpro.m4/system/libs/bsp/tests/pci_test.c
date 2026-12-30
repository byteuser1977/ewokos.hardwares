#include <stdio.h>
#include <string.h>
#include <bsp/bsp_pci.h>
#include <ewoksys/syscall.h>

ewokos_addr_t syscall3_raw(int code, ewokos_addr_t a, ewokos_addr_t b,
        ewokos_addr_t c) {
    (void)code; (void)a; (void)b; (void)c;
    return 0;
}

static void put32(uint8_t *ecam, unsigned bus, unsigned dev, unsigned fn,
        unsigned off, uint32_t v) {
    *(uint32_t *)(ecam + (bus << 20) + (dev << 15) + (fn << 12) + off) = v;
}

int main(void) {
    static uint8_t ecam[3 << 20];
    bsp_pci_t pci;
    memset(ecam, 0xff, sizeof(ecam));
    bsp_pci_attach(&pci, ecam);

    /* tg3 at bus 2 dev 0 fn 0, 64-bit BAR0 */
    put32(ecam, 2, 0, 0, 0x00, (0x1682u << 16) | 0x14e4u);
    put32(ecam, 2, 0, 0, 0x0c, 0x00000000u);
    put32(ecam, 2, 0, 0, 0x04, 0x0010u);
    put32(ecam, 2, 0, 0, 0x10, 0xc0000004u);
    put32(ecam, 2, 0, 0, 0x14, 0x0000000bu);
    put32(ecam, 2, 0, 0, 0x18, 0xc0010004u);
    put32(ecam, 2, 0, 0, 0x1c, 0x0000000bu);

    bsp_pci_loc_t loc;
    if (bsp_pci_find(&pci, 2, 0x14e4, 0x1682, &loc) != 0 || loc.dev != 0 ||
            loc.fn != 0 || loc.bus != 2) {
        printf("pci_find failed\n");
        return 1;
    }
    if (bsp_pci_find(&pci, 2, 0x14e4, 0x9999, &loc) == 0) {
        printf("pci_find false positive\n");
        return 1;
    }
    uint64_t bar = 0;
    if (bsp_pci_bar_addr(&pci, loc, 0, &bar) != 0 ||
            bar != 0x0000000bc0000000ULL) {
        printf("bar0 decode failed: %llx\n", (unsigned long long)bar);
        return 1;
    }
    if (bsp_pci_bar_addr(&pci, loc, 2, &bar) != 0 ||
            bar != 0x0000000bc0010000ULL) {
        printf("bar2 decode failed\n");
        return 1;
    }
    if (bsp_pci_enable(&pci, loc, 1) != 0 ||
            bsp_pci_read32(&pci, 2, 0, 0, 0x04) != 0x0016u) {
        printf("enable failed: %x\n",
                bsp_pci_read32(&pci, 2, 0, 0, 0x04));
        return 1;
    }
    printf("pci_test: PASS\n");
    return 0;
}
