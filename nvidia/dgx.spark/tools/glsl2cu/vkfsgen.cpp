#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spirv.h"
#include "spirv_to_glsl.h"
#include "vktuner_spirv.h"
int main(int argc, char **argv) {
    const uint32_t *words = kTunerFs;
    size_t nwords = sizeof(kTunerFs) / 4;
    if (argc > 1 && !strcmp(argv[1], "ref")) {
        words = kTunerFsRef; nwords = sizeof(kTunerFsRef) / 4;
    }
    char err[512] = {0};
    spirv_module *m = spirv_parse(words, nwords, err, sizeof(err));
    if (!m) { fprintf(stderr, "parse: %s\n", err); return 1; }
    const spirv_entry *e = spirv_find_entry(m, "main", 4 /*GLCompute?*/);
    if (!e) e = spirv_get_entry(m, 0);
    if (!e) { fprintf(stderr, "no entry\n"); return 1; }
    fprintf(stderr, "entry '%s' model=%u local=%u,%u,%u\n", e->name, e->exec_model,
            e->local_size[0], e->local_size[1], e->local_size[2]);
    spirv_geom_layout L;
    memset(&L, 0, sizeof(L));
    char *src = NULL;
    int rc = spirv_to_fullscreen_kernel(m, e, &L, &src, err, sizeof(err));
    if (rc != 0 || !src) { fprintf(stderr, "gate/emit failed rc=%d: %s\n", rc, err); return 1; }
    fprintf(stderr, "OK fs_route=%d samplers=%d flat=%d present=%d\n", L.fs_route, L.num_samplers, L.num_flat, L.fs_present);
    for (int i = 0; i < L.num_flat; i++)
        fprintf(stderr, "flat[%d] name=%s comps=%u off=%u set=%u bind=%u\n", i, L.flat[i].name, L.flat[i].comps, L.flat[i].offset, L.flat[i].set, L.flat[i].binding);
    FILE *f = stdout; fputs(src, f);
    return 0;
}
