/* SPDX-License-Identifier: MIT */
#include "sart.h"

bool sart_add_allowed_region(sart_dev_t* sart, void* phys, size_t sz) {
    (void)sart; (void)phys; (void)sz;
    return false;
}
bool sart_remove_allowed_region(sart_dev_t* sart, void* phys, size_t sz) {
    (void)sart; (void)phys; (void)sz;
    return false;
}
