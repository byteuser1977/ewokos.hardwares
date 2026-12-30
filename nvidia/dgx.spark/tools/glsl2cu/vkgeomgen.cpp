#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "spirv.h"
#include "spirv_to_glsl.h"
#include "vkteapot_spirv.h"
#include "vkmatrix_spirv.h"

static bool extract_spv(const char *path, const char *name, std::vector<uint32_t> &out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<char> buf((size_t)n + 1);
    if (fread(buf.data(), 1, (size_t)n, f) != (size_t)n) { fclose(f); return false; }
    fclose(f); buf[(size_t)n] = 0;
    char pat[128]; snprintf(pat, sizeof(pat), "%s[]", name);
    char *p = strstr(buf.data(), pat);
    if (!p) return false;
    p = strchr(p, '{'); if (!p) return false; p++;
    while (*p && *p != '}') {
        while (*p && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ',')) p++;
        if (*p == '}' || !*p) break;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 0);
        if (end == p) return false;
        out.push_back((uint32_t)v);
        p = end;
    }
    return !out.empty();
}

int main(int argc, char **argv) {
    const char *app = "teapot", *which = "xform", *outp = NULL;
    if (argc == 2 && (!strcmp(argv[1], "xform") || !strcmp(argv[1], "raster"))) {
        which = argv[1];
    } else if (argc >= 2) {
        app = argv[1];
        if (argc >= 3) which = argv[2];
        if (argc >= 4) outp = argv[3];
    }
    char err[512] = {0};
    std::vector<uint32_t> imgui_v, imgui_f;
    const uint32_t *vw = kTeapotVs, *fw = kTeapotFs;
    size_t vn = sizeof(kTeapotVs)/4, fn = sizeof(kTeapotFs)/4;
    if (!strcmp(app, "matrix")) {
        vw = kMatrixVs; fw = kMatrixFs;
        vn = sizeof(kMatrixVs)/4; fn = sizeof(kMatrixFs)/4;
    } else if (!strcmp(app, "imgui")) {
        const char *cpp = "../../../../../projects/imgui/backends/imgui_impl_vulkan.cpp";
        if (!extract_spv(cpp, "__glsl_shader_vert_spv", imgui_v) ||
            !extract_spv(cpp, "__glsl_shader_frag_spv", imgui_f)) {
            fprintf(stderr, "cannot extract imgui spv from %s\n", cpp); return 1;
        }
        vw = imgui_v.data(); vn = imgui_v.size();
        fw = imgui_f.data(); fn = imgui_f.size();
    }
    spirv_module *vm = spirv_parse(vw, vn, err, sizeof(err));
    if (!vm) { fprintf(stderr, "vs parse: %s\n", err); return 1; }
    spirv_module *fm = spirv_parse(fw, fn, err, sizeof(err));
    if (!fm) { fprintf(stderr, "fs parse: %s\n", err); return 1; }
    const spirv_entry *ve = NULL, *fe = NULL;
    for (int i = 0; i < spirv_num_entries(vm); i++) {
        const spirv_entry *e = spirv_get_entry(vm, i);
        if (e->exec_model == 0) ve = e;
    }
    for (int i = 0; i < spirv_num_entries(fm); i++) {
        const spirv_entry *e = spirv_get_entry(fm, i);
        if (e->exec_model == 4) fe = e;
    }
    if (!ve || !fe) { fprintf(stderr, "no vs/fs entries\n"); return 1; }
    spirv_geom_kernels K; memset(&K, 0, sizeof(K));
    if (spirv_to_geom_kernels(vm, ve, fm, fe, &K, err, sizeof(err)) != 0) {
        fprintf(stderr, "geom gen: %s\n", err); return 1;
    }
    fprintf(stderr, "layout app=%s vout_stride=%u attr_stride=%u tpw=%u fs_present=%d num_samplers=%d num_flat=%d\n",
            app, K.layout.vout_stride, K.layout.attr_stride, K.layout.geom_tpw, K.layout.fs_present,
            K.layout.num_samplers, K.layout.num_flat);
    for (int i = 0; i < K.layout.num_flat; i++)
        fprintf(stderr, "flat[%d] %s comps=%u off=%u set=%u bind=%u push=%d\n", i,
                K.layout.flat[i].name, K.layout.flat[i].comps, K.layout.flat[i].offset,
                K.layout.flat[i].set, K.layout.flat[i].binding, (int)K.layout.flat[i].is_push);
    for (int i = 0; i < K.layout.num_attrs; i++)
        fprintf(stderr, "attr[%d] loc=%u off=%u comps=%u\n", i,
                K.layout.attrs[i].location, K.layout.attrs[i].offset, K.layout.attrs[i].comps);
    for (int i = 0; i < K.layout.num_samplers; i++)
        fprintf(stderr, "sampler[%d] set=%u bind=%u\n", i, K.layout.sampler_set[i], K.layout.sampler_binding[i]);
    const char *src = !strcmp(which, "raster") ? K.raster : K.xform;
    if (!src) { fprintf(stderr, "no %s source\n", which); return 1; }
    if (outp) { FILE *f = fopen(outp, "wb"); fputs(src, f); fclose(f); }
    else fputs(src, stdout);
    return 0;
}
