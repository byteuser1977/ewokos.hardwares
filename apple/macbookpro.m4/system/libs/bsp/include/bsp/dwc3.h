#ifndef __QCOM8GEN3_DWC3_H
#define __QCOM8GEN3_DWC3_H

#include <ewoksys/ewokdef.h>

/* Take over a firmware-powered USB-C DWC3 core in the board's host mode.
 * base covers the core's xHCI, global and device register apertures. */
int dwc3_host_prepare(int id, ewokos_addr_t base);
int dwc3_host_prepare_atc(int atc_idx, int id, ewokos_addr_t base, int swap);
int dwc3_host_prepare_atc_usb2(int atc_idx, int id, ewokos_addr_t base);
int dwc3_atc_power_enable(int idx);
int dwc3_m4_power_enable(void);

#endif
