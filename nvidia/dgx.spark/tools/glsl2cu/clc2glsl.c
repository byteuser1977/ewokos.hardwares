/* Host-side OpenCL-C kernel -> exact GLSL for the GB10 cached kernel registry.
 * Usage: clc2glsl <kernel-source.cl> <kernel-name>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clc/clc.h"
#include "clc_to_glsl.h"

int main(int argc, char** argv) {
    FILE* f;
    long sz;
    char* src;
    char err[256] = {0};
    clc_program* prog;
    clc_function* fn;
    clc_glsl_info info;
    char* glsl;

    if (argc < 3) {
        fprintf(stderr, "usage: clc2glsl <kernel-source.cl> <kernel-name>\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    src = (char*)malloc((size_t)sz + 1);
    if (!src) {
        fclose(f);
        return 1;
    }
    if ((long)fread(src, 1, (size_t)sz, f) != sz) {
        fclose(f);
        free(src);
        return 1;
    }
    fclose(f);
    src[sz] = 0;

    prog = clc_parse(src, err, sizeof(err));
    if (!prog) {
        fprintf(stderr, "clc parse failed: %s\n", err);
        free(src);
        return 1;
    }
    fn = clc_program_find_kernel(prog, argv[2]);
    if (!fn) {
        fprintf(stderr, "kernel '%s' not found\n", argv[2]);
        free(src);
        return 1;
    }
    memset(&info, 0, sizeof(info));
    glsl = clc_to_glsl(prog, fn, &info, err, sizeof(err));
    if (!glsl) {
        fprintf(stderr, "clc_to_glsl failed: %s\n", err);
        free(src);
        return 1;
    }
    fputs(glsl, stdout);
    free(glsl);
    free(src);
    return 0;
}
