#!/usr/bin/env python3
"""Offline fullscreen-shader -> sm_121a cubin registry generator for GB10.

For each shader:
  1. take the exact fragment source the app hands to glShaderSource (after the
     runtime source rewrites the app applies, e.g. tuner's march budget),
  2. run glsl2cu/nir2cu to lower NIR -> CUDA C + metadata,
  3. compile the CUDA C with nvcc -arch=sm_121a -cubin on the build host,
  4. emit gb10_pgl_fs_table.h (hash/locals/uniform reflection/ssbo/tex mask)
     and gb10_pgl_fs_cubins.h (embedded cubin images).
"""
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "../../../../.."))
INC = os.path.join(ROOT, "hardwares/nvidia/dgx.spark/include")
import tempfile
WORK = os.environ.get("FS_BUILD_DIR", os.path.join(tempfile.gettempdir(), "gb10_fs_build"))
NVCC = os.environ.get("NVCC", "nvcc")

SHADERS = [
    {
        "name": "tuner",
        "gen": os.path.join(ROOT, "projects/3dapps/opengl/tuner/gen/tuner_glsl.h"),
        "var": "tuner_gpu_fs_glsl",
        # tuner.cpp apply_march_budget defaults: g_steps = 32, g_shsteps = 30
        "replace": [("domarch(ro,rd,100", "domarch(ro,rd,32")],
        # measured on GB10: a 1x256 workgroup (vertical 32-pixel warps) keeps
        # raymarch branch divergence minimal; 10x faster than 32x8.
        "local": [8, 8, 1],
        "minblocks": 18,
    },
    # Vulkan fullscreen kernels: the exact GLSL the SPIR-V -> GLSL transpiler
    # emits for vktuner's embedded SPIR-V (vktuner_spirv.h), generated here by
    # vkfsgen built from the same transpiler sources the runtime links.
    {
        "name": "vktuner",
        "vkgen": [],
        "mode": "raw",
        "local": [8, 8, 1],
        "minblocks": 18,
    },
    {
        "name": "vktuner_ref",
        "vkgen": ["ref"],
        "mode": "raw",
        "local": [8, 8, 1],
    },
    # Vulkan/OpenCL compute kernels transpiled from vktest's embedded SPIR-V.
    {
        "name": "vksaxpy",
        "vkclgen": "saxpy",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "vkmatmul",
        "vkclgen": "matmul",
        "mode": "raw",
        "local": [64, 1, 1],
    },
    {
        "name": "vkmath",
        "vkclgen": "math",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "vkmatrix",
        "vkclgen": "matrix",
        "mode": "raw",
        "local": [64, 1, 1],
    },
    # Vulkan two-pass geometry kernels transpiled from vkteapot's embedded
    # SPIR-V (xform pass writes vout, raster pass shades/tests depth into fb).
    {
        "name": "vkteapot_xform",
        "vkgeom": "xform",
        "mode": "raw",
    },
    {
        "name": "vkteapot_raster",
        "vkgeom": "raster",
        "mode": "raw",
    },
    # Vulkan ImGui overlay (shared by every Vulkan app) and vkmatrix's
    # fullscreen textured blit.  Each pair is compiled by the same
    # spirv_to_geom_kernels() the client calls at runtime, so the generated
    # source hash matches the two-pass geom_kind 5 program the daemon loads.
    {
        "name": "vkimgui_xform",
        "vkgeom": "imgui:xform",
        "mode": "raw",
    },
    {
        "name": "vkimgui_raster",
        "vkgeom": "imgui:raster",
        "mode": "raw",
    },
    {
        "name": "vkmatrix_xform",
        "vkgeom": "matrix:xform",
        "mode": "raw",
    },
    {
        "name": "vkmatrix_raster",
        "vkgeom": "matrix:raster",
        "mode": "raw",
    },
    # OpenCL-generated compute GLSL from clc_to_glsl (cltest saxpy).
    {
        "name": "cl_saxpy",
        "raw_file": "cl_saxpy.glsl",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "cl_matmul",
        "raw_file": "cl_matmul.glsl",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "cl_mathmix",
        "raw_file": "cl_mathmix.glsl",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "cl_task",
        "raw_file": "cl_task.glsl",
        "mode": "raw",
        "local": [256, 1, 1],
    },
    {
        "name": "cl_vadd",
        "raw_file": "cl_vadd.glsl",
        "mode": "raw",
        "local": [256, 1, 1],
    },
]


def extract_cstr(path, var):
    s = open(path, "r", encoding="utf-8").read()
    m = re.search(re.escape(var) + r"\s*=\s*\n(.*?);\n", s, re.S)
    if not m:
        m = re.search(re.escape(var) + r"\s*=\s*(.*?);\n", s, re.S)
    if not m:
        raise SystemExit("cannot find %s in %s" % (var, path))
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1), re.S)
    out = []
    for p in parts:
        out.append(p.encode("utf-8").decode("unicode_escape"))
    return "".join(out)


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def run(cmd, **kw):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)
    if r.returncode != 0:
        sys.stderr.write(r.stdout.decode("utf-8", "replace"))
        sys.stderr.write(r.stderr.decode("utf-8", "replace"))
        raise SystemExit("command failed: %s" % " ".join(cmd))
    return r.stdout.decode("utf-8", "replace")


def main():
    os.makedirs(WORK, exist_ok=True)
    nir2cu = os.path.join(HERE, "nir2cu")
    if not os.path.exists(nir2cu):
        raise SystemExit("build nir2cu first (make in tools/glsl2cu)")
    entries = []
    for idx, sh in enumerate(SHADERS):
        if "raw_file" in sh:
            src = open(os.path.join(HERE, sh["raw_file"]), "r", encoding="utf-8").read()
            mode = "--raw"
            ext = ".glsl"
        elif "vkgeom" in sh:
            spec = sh["vkgeom"]
            args = spec.split(":") if ":" in spec else [spec]
            src = run([os.path.join(HERE, "vkgeomgen")] + args)
            mode = "--raw"
            ext = ".glsl"
        elif "vkclgen" in sh:
            src = run([os.path.join(HERE, "vkclgen"), sh["vkclgen"]])
            mode = "--raw"
            ext = ".glsl"
        elif "vkgen" in sh:
            src = run([os.path.join(HERE, "vkfsgen")] + sh["vkgen"])
            mode = "--raw"
            ext = ".glsl"
        else:
            src = extract_cstr(sh["gen"], sh["var"])
            for a, b in sh.get("replace", []):
                src = src.replace(a, b)
            mode = "--fragment"
            ext = ".frag"
        key = fnv1a64(src.encode("utf-8"))
        frag = os.path.join(WORK, sh["name"] + ext)
        cu = os.path.join(WORK, sh["name"] + ".cu")
        cubin = os.path.join(WORK, sh["name"] + ".cubin")
        open(frag, "wb").write(src.encode("utf-8"))
        locargs = []
        if "local" in sh:
            l = sh["local"]
            locargs = ["--local", str(l[0]), str(l[1]), str(l[2])]
        if "minblocks" in sh:
            locargs += ["--minblocks", str(sh["minblocks"])]
        meta = run([nir2cu, mode, frag, "--meta"] + locargs)
        cu_src = run([nir2cu, mode, frag] + locargs)
        open(cu, "w", encoding="utf-8").write(cu_src)
        run([NVCC, "-arch=sm_121a", "-cubin", "-O3", "--use_fast_math", "-o", cubin, cu])
        cub = open(cubin, "rb").read()
        local = list(sh.get("local", [32, 8, 1]))
        unif_dwords = 0
        unifs = []
        nssbo = 0
        bindmap = []
        tex_mask = 0
        read_mask = 0
        for line in meta.splitlines():
            f = line.split()
            if not f:
                continue
            if f[0] == "local" and "local" not in sh:
                local = [int(f[1]), int(f[2]), int(f[3])]
            elif f[0] == "unif_dwords":
                unif_dwords = int(f[1])
            elif f[0] == "unif":
                unifs.append((f[1], int(f[2]), int(f[3])))
            elif f[0] == "num_ssbo":
                nssbo = int(f[1])
            elif f[0] == "ssbo":
                bindmap.append(int(f[4]))
            elif f[0] == "tex_mask":
                tex_mask = int(f[1])
            elif f[0] == "ssbo_read_mask":
                read_mask = int(f[1])
        entries.append(dict(id=0x100 + idx, name=sh["name"], hash=key,
                            local=local, unif_dwords=unif_dwords, unifs=unifs,
                            nssbo=nssbo, bindmap=bindmap, tex_mask=tex_mask,
                            read_mask=read_mask,
                            cubin=cub, src_len=len(src.encode("utf-8"))))
        print("built %s id=0x%x hash=0x%016x len=%d cubin=%d local=%s unif=%s tex=0x%x" %
              (sh["name"], entries[-1]["id"], key, entries[-1]["src_len"],
               len(cub), local, unifs, tex_mask))

    # ---- emit metadata table ----
    lines = []
    lines.append("/* Generated by tools/glsl2cu/gen_fs.py. Do not edit. */")
    lines.append("#ifndef GB10_PGL_FS_TABLE_H")
    lines.append("#define GB10_PGL_FS_TABLE_H")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    const char *name;")
    lines.append("    uint16_t offset;")
    lines.append("    uint8_t components;")
    lines.append("} gb10_fs_unif_t;")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    uint32_t id;")
    lines.append("    uint32_t src_len;")
    lines.append("    uint64_t src_hash;")
    lines.append("    const char *name;")
    lines.append("    uint32_t local[3];")
    lines.append("    uint32_t unif_dwords;")
    lines.append("    const gb10_fs_unif_t *unifs;")
    lines.append("    uint32_t nunifs;")
    lines.append("    uint32_t nssbo;")
    lines.append("    uint8_t bindmap[32];")
    lines.append("    uint32_t tex_mask;")
    lines.append("    uint32_t ssbo_read_mask;")
    lines.append("    uint32_t cubin_size;")
    lines.append("} gb10_fs_shader_t;")
    lines.append("")
    for e in entries:
        if e["unifs"]:
            lines.append("static const gb10_fs_unif_t gb10_fs_unif_%s[] = {" % e["name"])
            for (n, off, comp) in e["unifs"]:
                lines.append('    { "%s", %u, %u },' % (n, off, comp))
            lines.append("};")
    lines.append("")
    lines.append("static const gb10_fs_shader_t gb10_fs_shaders[] = {")
    for e in entries:
        bm = e["bindmap"] + [0] * (32 - len(e["bindmap"]))
        bm_s = ", ".join(str(x) for x in bm[:e["nssbo"]] or [0])
        u = ("gb10_fs_unif_" + e["name"]) if e["unifs"] else "0"
        lines.append("    { 0x%xu, %u, 0x%016xULL, \"%s\", { %u, %u, %u }, %u, %s, %u, %u, { %s }, 0x%xu, 0x%xu, %u }," %
                     (e["id"], e["src_len"], e["hash"], e["name"],
                      e["local"][0], e["local"][1], e["local"][2],
                      e["unif_dwords"], u, len(e["unifs"]), e["nssbo"],
                      bm_s, e["tex_mask"], e["read_mask"], len(e["cubin"])))
    lines.append("};")
    lines.append("#define GB10_FS_SHADER_COUNT %du" % len(entries))
    lines.append("")
    lines.append("static inline const gb10_fs_shader_t *gb10_fs_find_by_id(uint32_t id)")
    lines.append("{")
    lines.append("    unsigned i;")
    lines.append("    for (i = 0; i < GB10_FS_SHADER_COUNT; i++)")
    lines.append("        if (gb10_fs_shaders[i].id == id) return &gb10_fs_shaders[i];")
    lines.append("    return 0;")
    lines.append("}")
    lines.append("static inline const gb10_fs_shader_t *gb10_fs_find_by_src(const char *src, uint32_t len)")
    lines.append("{")
    lines.append("    unsigned i;")
    lines.append("    uint64_t h = 0xcbf29ce484222325ULL;")
    lines.append("    while (len--) { h ^= (uint8_t)*src++; h *= 0x100000001b3ULL; }")
    lines.append("    for (i = 0; i < GB10_FS_SHADER_COUNT; i++)")
    lines.append("        if (gb10_fs_shaders[i].src_hash == h) return &gb10_fs_shaders[i];")
    lines.append("    return 0;")
    lines.append("}")
    lines.append("#endif")
    open(os.path.join(INC, "gb10_pgl_fs_table.h"), "w", encoding="utf-8").write("\n".join(lines) + "\n")

    # ---- emit cubins ----
    c = []
    c.append("/* Generated by tools/glsl2cu/gen_fs.py. Do not edit. */")
    c.append("#ifndef GB10_PGL_FS_CUBINS_H")
    c.append("#define GB10_PGL_FS_CUBINS_H")
    c.append("#include <stdint.h>")
    for e in entries:
        c.append("static const uint8_t gb10_fs_cubin_%s[] = {" % e["name"])
        data = e["cubin"]
        for i in range(0, len(data), 16):
            c.append("\t" + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
        c.append("};")
    c.append("static inline const uint8_t *gb10_fs_cubin_ptr(uint32_t id, uint32_t *size)")
    c.append("{")
    c.append("    switch (id) {")
    for e in entries:
        c.append("    case 0x%xu: if (size) *size = sizeof(gb10_fs_cubin_%s); return gb10_fs_cubin_%s;" %
                 (e["id"], e["name"], e["name"]))
    c.append("    default: break;")
    c.append("    }")
    c.append("    if (size) *size = 0;")
    c.append("    return 0;")
    c.append("}")
    c.append("#endif")
    open(os.path.join(INC, "gb10_pgl_fs_cubins.h"), "w", encoding="utf-8").write("\n".join(c) + "\n")
    print("wrote headers to", INC)


if __name__ == "__main__":
    main()
