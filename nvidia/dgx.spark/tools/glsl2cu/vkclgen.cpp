#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spirv.h"
#include "spirv_to_glsl.h"
#include "vktest_spirv.h"
#include "vkmatrix_spirv.h"
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: vkclgen saxpy|matmul|math|matrix\n"); return 2; }
    const uint32_t *w = NULL; size_t n = 0;
    if (!strcmp(argv[1], "saxpy")) { w = kSpirvSaxpy; n = sizeof(kSpirvSaxpy)/4; }
    else if (!strcmp(argv[1], "matmul")) { w = kSpirvMatmul; n = sizeof(kSpirvMatmul)/4; }
    else if (!strcmp(argv[1], "math")) { w = kSpirvMath; n = sizeof(kSpirvMath)/4; }
    else if (!strcmp(argv[1], "matrix")) { w = kMatrixCs; n = sizeof(kMatrixCs)/4; }
    else return 2;
    char err[512] = {0};
    spirv_module *m = spirv_parse(w, n, err, sizeof(err));
    if (!m) { fprintf(stderr, "parse: %s\n", err); return 1; }
    const spirv_entry *e = spirv_get_entry(m, 0);
    if (!e) { fprintf(stderr, "no entry\n"); return 1; }
    spirv_glsl_info info; memset(&info, 0, sizeof(info));
    char *src = spirv_to_glsl(m, e, &info, err, sizeof(err));
    if (!src) { fprintf(stderr, "transpile '%s': %s\n", argv[1], err[0]?err:"(no reason)"); return 1; }
    fputs(src, stdout);
    return 0;
}
