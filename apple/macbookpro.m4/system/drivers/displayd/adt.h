/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_ADT_H
#define DISPLAYD_ADT_H
#include "types.h"

extern void* adt;

struct adt_property {
    char name[32];
    u32 size;
    u8 value[];
};

struct adt_segment_ranges {
    u64 phys;
    u64 iova;
    u64 remap;
    u32 size;
    u32 unk;
} PACKED;

struct adt_reserved_map {
    u64 iova;
    u64 phys;
    u32 size;
    u32 kind;
};

int adt_path_offset(const void* adt, const char* path);
int adt_path_offset_trace(const void* adt, const char* path, int* offsets);
int adt_first_child_offset(const void* adt, int nodeoffset);
const struct adt_property* adt_get_property(const void* adt, int nodeoffset, const char* name);
const void* adt_getprop(const void* adt, int nodeoffset, const char* name, u32* lenp);
int adt_getprop_copy(const void* adt, int nodeoffset, const char* name, void* out, size_t len);
bool adt_getprop_exact(const void* adt, int nodeoffset, const char* name, void* out, size_t len);
int adt_find_phandle_path(const void* adt, const char* root_path, u32 phandle, int* adt_path,
        size_t max_depth, char* path_buf, size_t path_buf_size);
int adt_get_reg(const void* adt, int* path, const char* prop, int idx, u64* addr, u64* size);
bool adt_is_compatible(const void* adt, int nodeoffset, const char* compat);
int adt_setprop(void* adt, int nodeoffset, const char* name, void* value, size_t len);
void adt_init_runtime(void);
int adt_get_dt_reserved_maps(u64 controller_reg, bool normalize_dva,
        struct adt_reserved_map* out, int max);

#define ADT_GETPROP(adt, nodeoffset, name, val) \
    adt_getprop_copy(adt, nodeoffset, name, (val), sizeof(*(val)))

#endif
