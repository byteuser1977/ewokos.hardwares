/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_FIRMWARE_H
#define DISPLAYD_FIRMWARE_H
#include "types.h"

enum fw_version {
    V_UNKNOWN = 0,
    V13_0,
    V13_1,
    V13_2,
    V13_3,
    V13_4,
    V13_5,
};

struct firmware_version {
    enum fw_version version;
};

extern struct firmware_version os_firmware;

#endif
