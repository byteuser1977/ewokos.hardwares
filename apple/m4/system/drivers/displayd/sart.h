/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_SART_H
#define DISPLAYD_SART_H
#include "types.h"

typedef struct sart_dev sart_dev_t;
bool sart_add_allowed_region(sart_dev_t* sart, void* phys, size_t sz);
bool sart_remove_allowed_region(sart_dev_t* sart, void* phys, size_t sz);
#endif
