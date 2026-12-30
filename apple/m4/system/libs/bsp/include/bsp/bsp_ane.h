#ifndef BSP_ANE_H
#define BSP_ANE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_ANE_PROG_SQUARE   1
#define BSP_ANE_PROG_CONVRELU 2
#define BSP_ANE_PROG_MAXPOOL  3

typedef struct {
    uint32_t id;
    uint32_t selector;
    uint32_t size;
    uint32_t span;
    uint32_t page;
    int output;
} bsp_ane_resource_t;

typedef struct {
    const char* name;
    const uint32_t* text;
    uint32_t text_words;
    const bsp_ane_resource_t* resources;
    int resources_count;
    int zero_resource;
} bsp_ane_program_t;

int bsp_ane_init(void);
int bsp_ane_run(const bsp_ane_program_t* prog,
        const uint8_t* const* inputs, uint8_t* const* outputs,
        uint64_t* elapsed_ns);
const bsp_ane_program_t* bsp_ane_program(int kind);
void bsp_ane_shutdown(void);
int bsp_ane_last_stage(void);

#ifdef __cplusplus
}
#endif

#endif
