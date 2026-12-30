/*
 * nir2cu.cpp - host-side NIR -> CUDA C emitter for GB10 (sm_121a) shaders.
 *
 * Consumes the linked compute NIR produced by the shared pglcompiler frontend
 * (the same frontend nvcompiler / v3dcompiler / shaderjit drive) and writes a
 * plain CUDA C `pgl_cs` kernel that nvcc compiles to a cubin offline.
 *
 * This NIR dialect is type-erased (no per-def type): bit-pattern kinds are
 * inferred from the producing op / consuming ops, and reinterprets are emitted
 * as __float_as_uint / __uint_as_float where a def is consumed both ways.
 *
 * Kernel ABI (fixed for every generated shader, the daemon packs 3 args):
 *   arg0 u64 ssbo_tbl : u64[nssbo] table of SSBO base VAs (binding order)
 *   arg1 u64 unif_ptr : default-block uniform blob (dword offsets from reflection)
 *   arg2 u64 tex_tbl  : PglTexDesc[unit] sampler descriptors
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <string>
#include <vector>
#include <unordered_map>

#include "pglcompiler_frontend.h"
#include "pglcompiler.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

enum K { K_UNK = 0, K_F = 1, K_U = 2, K_B = 3 };

struct Emitter {
    FILE *out;
    nir_shader *nir;
    const struct pglc_fe_shaders *sh;
    uint32_t nssbo;
    uint32_t bindmap[32];
    std::unordered_map<nir_def *, K> kind;
    std::unordered_map<nir_block *, int> bid;
    std::vector<nir_def *> defs;
    struct LoopCtx { nir_block *cont_blk; int cont_label; nir_block *brk_blk; int brk_label; };
    std::vector<LoopCtx> loops;
    int failed;
    unsigned min_blocks;
    char msg[512];
};

static void fail(Emitter *e, const char *fmt, ...)
{
    if (e->failed) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof(e->msg), fmt, ap);
    va_end(ap);
    e->failed = 1;
}

static bool is_fconst(nir_def *d, nir_load_const_instr **out)
{
    if (!d) return false;
    nir_instr *in = nir_def_instr(d);
    if (in && in->type == nir_instr_type_load_const) {
        if (out) *out = nir_instr_as_load_const(in);
        return true;
    }
    return false;
}

static bool is_undef(nir_def *d)
{
    if (!d) return false;
    nir_instr *in = nir_def_instr(d);
    return in && in->type == nir_instr_type_undef;
}

static std::string var(nir_def *d)
{
    char b[24];
    snprintf(b, sizeof(b), "v%u", d->index);
    return b;
}

static std::string comp_of(nir_def *d, int c)
{
    std::string v = var(d);
    if (d->num_components == 1)
        return v;
    if (c >= d->num_components) c = 0;
    char b[4] = {'.', "xyzw"[c], 0, 0};
    return v + b;
}

static std::string ctype(K k, int n)
{
    bool f = (k == K_F);
    if (n == 1)
        return f ? "float" : "unsigned int";
    char b[32];
    snprintf(b, sizeof(b), "%s%d", f ? "float" : "uint", n);
    return b;
}

static std::string const_lit(nir_load_const_instr *lc, int comp, K want)
{
    nir_def *d = &lc->def;
    if (comp >= d->num_components) comp = 0;
    uint32_t u = lc->value[comp].u32;
    char b[64];
    if (want == K_F)
        snprintf(b, sizeof(b), "__uint_as_float(0x%08xu)", u);
    else
        snprintf(b, sizeof(b), "0x%08xu", u);
    return b;
}

static bool def_const_u32(nir_def *d, uint32_t *out)
{
    int comp = 0;
    for (int depth = 0; depth < 16 && d; depth++) {
        nir_load_const_instr *lc;
        if (is_fconst(d, &lc)) {
            int nc = d->num_components;
            int c = comp < nc ? comp : 0;
            *out = lc->value[c].u32;
            return true;
        }
        if (is_undef(d)) { *out = 0; return true; }
        nir_instr *in = nir_def_instr(d);
        if (!in || in->type != nir_instr_type_alu) return false;
        nir_alu_instr *a = nir_instr_as_alu(in);
        if (a->op == nir_op_mov || a->op == nir_op_f2f32 ||
            a->op == nir_op_i2i32 || a->op == nir_op_u2u32 ||
            a->op == nir_op_b2i32) {
            nir_def *sd = a->src[0].src.ssa;
            if (sd->num_components > 1)
                comp = a->src[0].swizzle[comp < 4 ? comp : 0];
            d = sd;
        } else if (a->op == nir_op_vec2 || a->op == nir_op_vec3 ||
                   a->op == nir_op_vec4) {
            nir_alu_src *as = &a->src[comp];
            nir_def *sd = as->src.ssa;
            int c2 = sd->num_components > 1 ? as->swizzle[0] : 0;
            comp = c2;
            d = sd;
        } else {
            return false;
        }
    }
    return false;
}

static std::string expr_of(Emitter *e, nir_def *d, int comp, K want)
{
    nir_load_const_instr *lc;
    if (is_fconst(d, &lc))
        return const_lit(lc, comp, want);
    if (is_undef(d))
        return want == K_F ? "0.0f" : "0u";
    K k = e->kind[d];
    std::string raw = comp_of(d, comp);
    if (want == K_F && k != K_F)
        return "__uint_as_float((unsigned int)(" + raw + "))";
    if (want != K_F && k == K_F)
        return "__float_as_uint(" + raw + ")";
    return raw;
}

static std::string asrc(Emitter *e, nir_alu_instr *a, int si, int c, K want)
{
    nir_alu_src *s = &a->src[si];
    nir_def *d = s->src.ssa;
    if (!d) { fail(e, "null alu src"); return "0"; }
    int sc = 0;
    if (d->num_components > 1) {
        sc = s->swizzle[c];
        if (sc >= d->num_components) sc = 0;
    }
    return expr_of(e, d, sc, want);
}

static std::string asrc0(Emitter *e, nir_alu_instr *a, int si, K want)
{
    nir_alu_src *s = &a->src[si];
    nir_def *d = s->src.ssa;
    if (!d) { fail(e, "null alu src"); return "0"; }
    int sc = 0;
    if (d->num_components > 1) {
        sc = s->swizzle[0];
        if (sc >= d->num_components) sc = 0;
    }
    return expr_of(e, d, sc, want);
}

/* kind of the output of ops whose kind is fixed by the opcode */
static K op_out_kind_fixed(nir_op op)
{
    switch (op) {
    case nir_op_fadd: case nir_op_fsub: case nir_op_fmul: case nir_op_fdiv:
    case nir_op_fmin: case nir_op_fmax: case nir_op_fmod: case nir_op_frem:
    case nir_op_fpow: case nir_op_ffma: case nir_op_ffma_weak:
    case nir_op_flrp: case nir_op_fneg: case nir_op_fabs: case nir_op_fsqrt:
    case nir_op_frsq: case nir_op_frcp: case nir_op_ffloor: case nir_op_fceil:
    case nir_op_ftrunc: case nir_op_fround_even: case nir_op_ffract:
    case nir_op_fsin: case nir_op_fcos: case nir_op_ftanh: case nir_op_fexp2:
    case nir_op_flog2: case nir_op_fsat: case nir_op_fsign:
    case nir_op_fdot2: case nir_op_fdot3: case nir_op_fdot4:
    case nir_op_fdot2_replicated: case nir_op_fdot3_replicated: case nir_op_fdot4_replicated:
    case nir_op_fdph: case nir_op_fdph_replicated:
    case nir_op_f2f32: case nir_op_i2f32: case nir_op_u2f32: case nir_op_b2f32:
    case nir_op_seq: case nir_op_sne: case nir_op_slt: case nir_op_sge:
        return K_F;
    case nir_op_flt: case nir_op_flt32: case nir_op_fge: case nir_op_fge32:
    case nir_op_feq: case nir_op_feq32: case nir_op_fneu: case nir_op_fneu32:
    case nir_op_fltu: case nir_op_fltu32: case nir_op_fgeu: case nir_op_fgeu32:
    case nir_op_fequ: case nir_op_fequ32: case nir_op_fneo: case nir_op_fneo32:
    case nir_op_funord: case nir_op_funord32: case nir_op_ford: case nir_op_ford32:
    case nir_op_ilt: case nir_op_ilt32: case nir_op_ige: case nir_op_ige32:
    case nir_op_ieq: case nir_op_ieq32: case nir_op_ine: case nir_op_ine32:
    case nir_op_ult: case nir_op_ult32: case nir_op_uge: case nir_op_uge32:
    case nir_op_b32any_fnequal2: case nir_op_b32any_fnequal3: case nir_op_b32any_fnequal4:
    case nir_op_b32all_fequal2: case nir_op_b32all_fequal3: case nir_op_b32all_fequal4:
    case nir_op_b32any_inequal2: case nir_op_b32any_inequal3: case nir_op_b32any_inequal4:
    case nir_op_b32all_iequal2: case nir_op_b32all_iequal3: case nir_op_b32all_iequal4:
        return K_B;
    case nir_op_iadd: case nir_op_isub: case nir_op_imul:
    case nir_op_ineg: case nir_op_iabs:
    case nir_op_ishl: case nir_op_ishr: case nir_op_ushr: case nir_op_umin:
    case nir_op_umax: case nir_op_imin: case nir_op_imax: case nir_op_udiv:
    case nir_op_umod: case nir_op_idiv: case nir_op_irem: case nir_op_imod:
    case nir_op_f2i32: case nir_op_f2i32_rtne: case nir_op_f2u32: case nir_op_f2u32_rtne:
    case nir_op_b2i32: case nir_op_i2i32: case nir_op_u2u32:
        return K_U;
    default:
        return K_UNK;
    }
}

/* expected input kind for an alu op source slot; K_UNK = derive from dest */
static K op_in_kind(nir_op op, int si, K out)
{
    switch (op) {
    case nir_op_mov: case nir_op_f2f32: case nir_op_i2i32: case nir_op_u2u32:
    case nir_op_b2i32:
    case nir_op_vec2: case nir_op_vec3: case nir_op_vec4:
        return out;
    case nir_op_f2i32: case nir_op_f2i32_rtne: case nir_op_f2u32: case nir_op_f2u32_rtne:
        return K_F;
    case nir_op_i2f32: case nir_op_u2f32:
        return K_U;
    case nir_op_b2f32:
        return K_B;
    case nir_op_bcsel: case nir_op_b32csel:
        return si == 0 ? K_B : out;
    case nir_op_inot:
        return out == K_B ? K_B : K_U;
    case nir_op_fneg: case nir_op_fabs: case nir_op_fsqrt: case nir_op_frsq:
    case nir_op_frcp: case nir_op_ffloor: case nir_op_fceil: case nir_op_ftrunc:
    case nir_op_fround_even: case nir_op_ffract: case nir_op_fsin: case nir_op_fcos:
    case nir_op_ftanh: case nir_op_fexp2: case nir_op_flog2: case nir_op_fsat:
    case nir_op_fsign:
        return K_F;
    case nir_op_fadd: case nir_op_fsub: case nir_op_fmul: case nir_op_fdiv:
    case nir_op_fmin: case nir_op_fmax: case nir_op_fmod: case nir_op_frem:
    case nir_op_fpow: case nir_op_ffma: case nir_op_ffma_weak:
    case nir_op_flrp: case nir_op_fdot2: case nir_op_fdot3: case nir_op_fdot4:
    case nir_op_fdot2_replicated: case nir_op_fdot3_replicated: case nir_op_fdot4_replicated:
    case nir_op_fdph: case nir_op_fdph_replicated:
    case nir_op_seq: case nir_op_sne: case nir_op_slt: case nir_op_sge:
        return K_F;
    case nir_op_flt: case nir_op_flt32: case nir_op_fge: case nir_op_fge32:
    case nir_op_feq: case nir_op_feq32: case nir_op_fneu: case nir_op_fneu32:
    case nir_op_fltu: case nir_op_fltu32: case nir_op_fgeu: case nir_op_fgeu32:
    case nir_op_fequ: case nir_op_fequ32: case nir_op_fneo: case nir_op_fneo32:
    case nir_op_funord: case nir_op_funord32: case nir_op_ford: case nir_op_ford32:
    case nir_op_b32any_fnequal2: case nir_op_b32any_fnequal3: case nir_op_b32any_fnequal4:
    case nir_op_b32all_fequal2: case nir_op_b32all_fequal3: case nir_op_b32all_fequal4:
        return K_F;
    case nir_op_ilt: case nir_op_ilt32: case nir_op_ige: case nir_op_ige32:
    case nir_op_ieq: case nir_op_ieq32: case nir_op_ine: case nir_op_ine32:
    case nir_op_ult: case nir_op_ult32: case nir_op_uge: case nir_op_uge32:
    case nir_op_b32any_inequal2: case nir_op_b32any_inequal3: case nir_op_b32any_inequal4:
    case nir_op_b32all_iequal2: case nir_op_b32all_iequal3: case nir_op_b32all_iequal4:
    case nir_op_iadd: case nir_op_isub: case nir_op_imul: case nir_op_iand:
    case nir_op_ior: case nir_op_ixor: case nir_op_ineg: case nir_op_iabs:
    case nir_op_ishl: case nir_op_ishr: case nir_op_ushr: case nir_op_umin:
    case nir_op_umax: case nir_op_imin: case nir_op_imax: case nir_op_udiv:
    case nir_op_umod: case nir_op_idiv: case nir_op_irem: case nir_op_imod:
        return K_U;
    default:
        return K_UNK;
    }
}

static void assign_kind(Emitter *e, nir_def *d, K k)
{
    if (!d || k == K_UNK) return;
    if (is_fconst(d, NULL) || is_undef(d)) return;
    K &cur = e->kind[d];
    if (cur == K_UNK)
        cur = k;
}

static void resolve_kinds(Emitter *e)
{
    nir_function_impl *impl = nir_shader_get_entrypoint(e->nir);
    for (int pass = 0; pass < 2; pass++) {
        bool cmp = (pass == 1);
        for (int iter = 0; iter < 32; iter++) {
            bool changed = false;
            auto note = [&](nir_def *d, K k) {
                if (!d || k == K_UNK) return;
                if (is_fconst(d, NULL) || is_undef(d)) return;
                if (e->kind[d] == K_UNK) { e->kind[d] = k; changed = true; }
            };
            nir_foreach_block(b, impl) {
                nir_foreach_instr(instr, b) {
                    nir_def *d = nir_instr_def(instr);
                    if (!d) continue;
                    if (instr->type == nir_instr_type_alu) {
                        nir_alu_instr *a = nir_instr_as_alu(instr);
                        if (!cmp) {
                            K ok = op_out_kind_fixed(a->op);
                            if (ok != K_UNK) {
                                if (e->kind[d] != ok) { e->kind[d] = ok; changed = true; }
                            } else if (a->op == nir_op_inot) {
                                K sk = e->kind[a->src[0].src.ssa];
                                if (sk == K_B) {
                                    if (e->kind[d] != K_B) { e->kind[d] = K_B; changed = true; }
                                } else if (sk != K_UNK && e->kind[d] == K_UNK) {
                                    e->kind[d] = K_U; changed = true;
                                }
                            } else if (a->op == nir_op_iand || a->op == nir_op_ior ||
                                       a->op == nir_op_ixor) {
                                int nin = nir_op_infos[a->op].num_inputs;
                                for (int i = 0; i < nin; i++) {
                                    if (e->kind[a->src[i].src.ssa] == K_B &&
                                        e->kind[d] != K_B) {
                                        e->kind[d] = K_B; changed = true;
                                    }
                                }
                            }
                        }
                        K ok = e->kind[d];
                        if (a->op == nir_op_mov || a->op == nir_op_f2f32 ||
                            a->op == nir_op_i2i32 || a->op == nir_op_u2u32 ||
                            a->op == nir_op_b2i32) {
                            K sk = e->kind[a->src[0].src.ssa];
                            note(d, sk);
                            note(a->src[0].src.ssa, e->kind[d]);
                        } else if (a->op == nir_op_vec2 || a->op == nir_op_vec3 || a->op == nir_op_vec4) {
                            int nin = nir_op_infos[a->op].num_inputs;
                            for (int i = 0; i < nin; i++) {
                                note(d, e->kind[a->src[i].src.ssa]);
                                note(a->src[i].src.ssa, e->kind[d]);
                            }
                        } else if (a->op == nir_op_bcsel || a->op == nir_op_b32csel) {
                            note(d, e->kind[a->src[1].src.ssa]);
                            note(d, e->kind[a->src[2].src.ssa]);
                            note(a->src[1].src.ssa, e->kind[d]);
                            note(a->src[2].src.ssa, e->kind[d]);
                            note(a->src[0].src.ssa, K_B);
                        } else if (a->op == nir_op_inot) {
                            K sk = e->kind[a->src[0].src.ssa];
                            if (ok == K_UNK) { note(d, sk == K_B ? K_B : K_U); ok = e->kind[d]; }
                            note(a->src[0].src.ssa, ok == K_B ? K_B : K_U);
                        } else {
                            int nin = nir_op_infos[a->op].num_inputs;
                            for (int i = 0; i < nin; i++) {
                                K ik = op_in_kind(a->op, i, ok);
                                note(a->src[i].src.ssa, ik);
                            }
                        }
                    } else if (instr->type == nir_instr_type_phi) {
                        nir_phi_instr *ph = nir_instr_as_phi(instr);
                        K ok = e->kind[d];
                        nir_foreach_phi_src(ps, ph) {
                            note(d, e->kind[ps->src.ssa]);
                            note(ps->src.ssa, e->kind[d]);
                        }
                    } else if (instr->type == nir_instr_type_tex) {
                        nir_tex_instr *tx = nir_instr_as_tex(instr);
                        if (!cmp) {
                            if (e->kind[d] != K_F) { e->kind[d] = K_F; changed = true; }
                        }
                        int ci = nir_tex_instr_src_index(tx, nir_tex_src_coord);
                        if (ci >= 0)
                            note(tx->src[ci].src.ssa, K_F);
                    } else if (instr->type == nir_instr_type_intrinsic) {
                        nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
                        switch (in->intrinsic) {
                        case nir_intrinsic_load_global_invocation_id:
                        case nir_intrinsic_load_local_invocation_id:
                        case nir_intrinsic_load_workgroup_id:
                        case nir_intrinsic_load_num_workgroups:
                        case nir_intrinsic_load_local_invocation_index:
                            if (!cmp && e->kind[d] != K_U) { e->kind[d] = K_U; changed = true; }
                            break;
                        case nir_intrinsic_load_uniform:
                            note(in->src[0].ssa, K_U);
                            break;
                        case nir_intrinsic_load_ssbo:
                            note(in->src[0].ssa, K_U);
                            note(in->src[1].ssa, K_U);
                            break;
                        case nir_intrinsic_store_ssbo:
                            note(in->src[1].ssa, K_U);
                            note(in->src[2].ssa, K_U);
                            break;
                        case nir_intrinsic_ssbo_atomic:
                            if (!cmp && e->kind[d] != K_U) { e->kind[d] = K_U; changed = true; }
                            note(in->src[0].ssa, K_U);
                            note(in->src[1].ssa, K_U);
                            note(in->src[2].ssa, K_U);
                            break;
                        default:
                            break;
                        }
                    }
                }
            }
            if (!changed) break;
        }
    }
    for (size_t i = 0; i < e->defs.size(); i++) {
        nir_def *d = e->defs[i];
        if (is_fconst(d, NULL) || is_undef(d)) continue;
        if (e->kind[d] == K_UNK)
            e->kind[d] = K_U;
    }
}

static void emit_alu(Emitter *e, nir_alu_instr *a)
{
    nir_def *d = nir_instr_def(&a->instr);
    if (!d) return;
    int n = d->num_components;
    K dk = e->kind[d];
    std::vector<std::string> ex(n);
    char b[512];

#define SC(si, c) asrc(e, a, si, c, ik)
    switch (a->op) {
    case nir_op_mov: case nir_op_f2f32: case nir_op_i2i32: case nir_op_u2u32:
    case nir_op_b2i32:
        for (int c = 0; c < n; c++) ex[c] = asrc(e, a, 0, c, dk);
        break;
    case nir_op_vec2: case nir_op_vec3: case nir_op_vec4:
        for (int c = 0; c < n; c++) ex[c] = asrc0(e, a, c, dk);
        break;
    case nir_op_fadd: case nir_op_fsub: case nir_op_fmul: case nir_op_fdiv:
    case nir_op_fmin: case nir_op_fmax: case nir_op_fpow: case nir_op_ffma:
    case nir_op_ffma_weak: case nir_op_flrp:
    case nir_op_fdot2: case nir_op_fdot3: case nir_op_fdot4:
    case nir_op_fdot2_replicated: case nir_op_fdot3_replicated: case nir_op_fdot4_replicated:
    case nir_op_fdph: case nir_op_fdph_replicated: {
        K ik = K_F;
        if (a->op == nir_op_fadd) {
            for (int c = 0; c < n; c++) ex[c] = "(" + SC(0, c) + " + " + SC(1, c) + ")";
        } else if (a->op == nir_op_fsub) {
            for (int c = 0; c < n; c++) ex[c] = "(" + SC(0, c) + " - " + SC(1, c) + ")";
        } else if (a->op == nir_op_fmul) {
            for (int c = 0; c < n; c++) ex[c] = "(" + SC(0, c) + " * " + SC(1, c) + ")";
        } else if (a->op == nir_op_fdiv) {
            for (int c = 0; c < n; c++) ex[c] = "(" + SC(0, c) + " / " + SC(1, c) + ")";
        } else if (a->op == nir_op_fmin) {
            for (int c = 0; c < n; c++) ex[c] = "fminf(" + SC(0, c) + ", " + SC(1, c) + ")";
        } else if (a->op == nir_op_fmax) {
            for (int c = 0; c < n; c++) ex[c] = "fmaxf(" + SC(0, c) + ", " + SC(1, c) + ")";
        } else if (a->op == nir_op_fpow) {
            for (int c = 0; c < n; c++) ex[c] = "powf(" + SC(0, c) + ", " + SC(1, c) + ")";
        } else if (a->op == nir_op_ffma || a->op == nir_op_ffma_weak) {
            for (int c = 0; c < n; c++)
                ex[c] = "fmaf(" + SC(0, c) + ", " + SC(1, c) + ", " + SC(2, c) + ")";
        } else if (a->op == nir_op_flrp) {
            for (int c = 0; c < n; c++) {
                std::string x = SC(0, c), y = SC(1, c), t = SC(2, c);
                ex[c] = "(" + x + " + " + t + " * (" + y + " - " + x + "))";
            }
        } else if (a->op == nir_op_fdot2 || a->op == nir_op_fdot2_replicated ||
                   a->op == nir_op_fdot3 || a->op == nir_op_fdot3_replicated ||
                   a->op == nir_op_fdot4 || a->op == nir_op_fdot4_replicated) {
            int k = (a->op == nir_op_fdot2 || a->op == nir_op_fdot2_replicated) ? 2 :
                    (a->op == nir_op_fdot3 || a->op == nir_op_fdot3_replicated) ? 3 : 4;
            std::string s;
            for (int i = 0; i < k; i++) {
                if (i) s += " + ";
                s += "(" + asrc(e, a, 0, i, K_F) + ") * (" + asrc(e, a, 1, i, K_F) + ")";
            }
            ex[0] = "(" + s + ")";
            if (a->op == nir_op_fdot2_replicated || a->op == nir_op_fdot3_replicated ||
                a->op == nir_op_fdot4_replicated)
                for (int c = 1; c < n; c++) ex[c] = ex[0];
        } else { /* fdph */
            bool uses_w = (a->op == nir_op_fdph || a->op == nir_op_fdph_replicated);
            std::string s;
            for (int i = 0; i < 3; i++) {
                if (i) s += " + ";
                s += "(" + asrc(e, a, 0, i, K_F) + ") * (" + asrc(e, a, 1, i, K_F) + ")";
            }
            if (uses_w) s += " + (" + asrc(e, a, 1, 3, K_F) + ")";
            ex[0] = "(" + s + ")";
            if (a->op == nir_op_fdph_replicated)
                for (int c = 1; c < n; c++) ex[c] = ex[0];
        }
        break;
    }
    case nir_op_fmod: case nir_op_frem: {
        K ik = K_F;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c), y = SC(1, c);
            if (a->op == nir_op_fmod)
                ex[c] = "((" + x + ") - (" + y + ") * floorf((" + x + ") / (" + y + ")))";
            else
                ex[c] = "((" + x + ") - (" + y + ") * truncf((" + x + ") / (" + y + ")))";
        }
        break;
    }
    case nir_op_fneg: case nir_op_fabs: case nir_op_fsqrt: case nir_op_frsq:
    case nir_op_frcp: case nir_op_ffloor: case nir_op_fceil: case nir_op_ftrunc:
    case nir_op_fround_even: case nir_op_ffract: case nir_op_fsin: case nir_op_fcos:
    case nir_op_ftanh: case nir_op_fexp2: case nir_op_flog2: case nir_op_fsat:
    case nir_op_fsign: {
        K ik = K_F;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c);
            switch (a->op) {
            case nir_op_fneg: ex[c] = "(-" + x + ")"; break;
            case nir_op_fabs: ex[c] = "fabsf(" + x + ")"; break;
            case nir_op_fsqrt: ex[c] = "sqrtf(" + x + ")"; break;
            case nir_op_frsq: ex[c] = "rsqrtf(" + x + ")"; break;
            case nir_op_frcp: ex[c] = "(1.0f / (" + x + "))"; break;
            case nir_op_ffloor: ex[c] = "floorf(" + x + ")"; break;
            case nir_op_fceil: ex[c] = "ceilf(" + x + ")"; break;
            case nir_op_ftrunc: ex[c] = "truncf(" + x + ")"; break;
            case nir_op_fround_even: ex[c] = "rintf(" + x + ")"; break;
            case nir_op_ffract: ex[c] = "((" + x + ") - floorf(" + x + "))"; break;
            case nir_op_fsin: ex[c] = "__sinf(" + x + ")"; break;
            case nir_op_fcos: ex[c] = "__cosf(" + x + ")"; break;
            case nir_op_ftanh: ex[c] = "tanhf(" + x + ")"; break;
            case nir_op_fexp2: ex[c] = "exp2f(" + x + ")"; break;
            case nir_op_flog2: ex[c] = "log2f(" + x + ")"; break;
            case nir_op_fsat:
                ex[c] = "((" + x + ") < 0.0f ? 0.0f : ((" + x + ") > 1.0f ? 1.0f : (" + x + ")))";
                break;
            default:
                ex[c] = "((" + x + ") > 0.0f ? 1.0f : ((" + x + ") < 0.0f ? -1.0f : 0.0f))";
                break;
            }
        }
        break;
    }
    case nir_op_f2i32: case nir_op_f2i32_rtne: {
        K ik = K_F;
        for (int c = 0; c < n; c++) ex[c] = "((unsigned int)(int)(" + SC(0, c) + "))";
        break;
    }
    case nir_op_f2u32: case nir_op_f2u32_rtne: {
        K ik = K_F;
        for (int c = 0; c < n; c++) ex[c] = "((unsigned int)(" + SC(0, c) + "))";
        break;
    }
    case nir_op_i2f32: {
        K ik = K_U;
        for (int c = 0; c < n; c++) ex[c] = "((float)(int)(" + SC(0, c) + "))";
        break;
    }
    case nir_op_u2f32: {
        K ik = K_U;
        for (int c = 0; c < n; c++) ex[c] = "((float)(unsigned int)(" + SC(0, c) + "))";
        break;
    }
    case nir_op_b2f32: {
        K ik = K_B;
        for (int c = 0; c < n; c++) ex[c] = "(((" + SC(0, c) + ") != 0u) ? 1.0f : 0.0f)";
        break;
    }
    case nir_op_bcsel: case nir_op_b32csel: {
        K ik = K_B;
        for (int c = 0; c < n; c++) {
            std::string cond = asrc(e, a, 0, c, K_B);
            std::string v1 = asrc(e, a, 1, c, dk);
            std::string v2 = asrc(e, a, 2, c, dk);
            ex[c] = "((" + cond + ") != 0u ? (" + v1 + ") : (" + v2 + "))";
        }
        break;
    }
    case nir_op_flt: case nir_op_flt32: case nir_op_fge: case nir_op_fge32:
    case nir_op_feq: case nir_op_feq32: case nir_op_fneu: case nir_op_fneu32:
    case nir_op_fltu: case nir_op_fltu32: case nir_op_fgeu: case nir_op_fgeu32:
    case nir_op_fequ: case nir_op_fequ32: case nir_op_fneo: case nir_op_fneo32:
    case nir_op_funord: case nir_op_funord32: case nir_op_ford: case nir_op_ford32: {
        K ik = K_F;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c), y = SC(1, c), cond;
            switch (a->op) {
            case nir_op_flt: case nir_op_flt32: cond = x + " < " + y; break;
            case nir_op_fge: case nir_op_fge32: cond = x + " >= " + y; break;
            case nir_op_feq: case nir_op_feq32: cond = x + " == " + y; break;
            case nir_op_fneu: case nir_op_fneu32: cond = x + " != " + y; break;
            case nir_op_fltu: case nir_op_fltu32: cond = "isnan(" + x + ") || isnan(" + y + ") || " + x + " < " + y; break;
            case nir_op_fgeu: case nir_op_fgeu32: cond = "isnan(" + x + ") || isnan(" + y + ") || " + x + " >= " + y; break;
            case nir_op_fequ: case nir_op_fequ32: cond = "isnan(" + x + ") || isnan(" + y + ") || " + x + " == " + y; break;
            case nir_op_fneo: case nir_op_fneo32: cond = "!isnan(" + x + ") && !isnan(" + y + ") && " + x + " != " + y; break;
            case nir_op_funord: case nir_op_funord32: cond = "isnan(" + x + ") || isnan(" + y + ")"; break;
            default: cond = "!isnan(" + x + ") && !isnan(" + y + ")"; break;
            }
            ex[c] = "(((int)(" + cond + ")) ? 1u : 0u)";
        }
        break;
    }
    case nir_op_ilt: case nir_op_ilt32: case nir_op_ige: case nir_op_ige32:
    case nir_op_ieq: case nir_op_ieq32: case nir_op_ine: case nir_op_ine32:
    case nir_op_ult: case nir_op_ult32: case nir_op_uge: case nir_op_uge32: {
        K ik = K_U;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c), y = SC(1, c), cond;
            switch (a->op) {
            case nir_op_ilt: case nir_op_ilt32: cond = "(int)(" + x + ") < (int)(" + y + ")"; break;
            case nir_op_ige: case nir_op_ige32: cond = "(int)(" + x + ") >= (int)(" + y + ")"; break;
            case nir_op_ieq: case nir_op_ieq32: cond = "(unsigned int)(" + x + ") == (unsigned int)(" + y + ")"; break;
            case nir_op_ine: case nir_op_ine32: cond = "(unsigned int)(" + x + ") != (unsigned int)(" + y + ")"; break;
            case nir_op_ult: case nir_op_ult32: cond = "(unsigned int)(" + x + ") < (unsigned int)(" + y + ")"; break;
            default: cond = "(unsigned int)(" + x + ") >= (unsigned int)(" + y + ")"; break;
            }
            ex[c] = "(((int)(" + cond + ")) ? 1u : 0u)";
        }
        break;
    }
    case nir_op_b32any_fnequal2: case nir_op_b32any_fnequal3: case nir_op_b32any_fnequal4:
    case nir_op_b32all_fequal2: case nir_op_b32all_fequal3: case nir_op_b32all_fequal4:
    case nir_op_b32any_inequal2: case nir_op_b32any_inequal3: case nir_op_b32any_inequal4:
    case nir_op_b32all_iequal2: case nir_op_b32all_iequal3: case nir_op_b32all_iequal4: {
        bool is_f = (a->op == nir_op_b32any_fnequal2 || a->op == nir_op_b32any_fnequal3 ||
                     a->op == nir_op_b32any_fnequal4 || a->op == nir_op_b32all_fequal2 ||
                     a->op == nir_op_b32all_fequal3 || a->op == nir_op_b32all_fequal4);
        bool is_any = (a->op == nir_op_b32any_fnequal2 || a->op == nir_op_b32any_fnequal3 ||
                       a->op == nir_op_b32any_fnequal4 || a->op == nir_op_b32any_inequal2 ||
                       a->op == nir_op_b32any_inequal3 || a->op == nir_op_b32any_inequal4);
        int k = (a->op == nir_op_b32any_fnequal2 || a->op == nir_op_b32all_fequal2 ||
                 a->op == nir_op_b32any_inequal2 || a->op == nir_op_b32all_iequal2) ? 2 :
                (a->op == nir_op_b32any_fnequal3 || a->op == nir_op_b32all_fequal3 ||
                 a->op == nir_op_b32any_inequal3 || a->op == nir_op_b32all_iequal3) ? 3 : 4;
        K ik = is_f ? K_F : K_U;
        std::string s = is_any ? "((int)(0" : "((int)(1";
        for (int i = 0; i < k; i++) {
            std::string x = asrc(e, a, 0, i, ik), y = asrc(e, a, 1, i, ik);
            s += is_any ? " || (" : " && (";
            if (is_f)
                s += x + (is_any ? " != " : " == ") + y + ")";
            else
                s += "(unsigned int)(" + x + ") " + (is_any ? "!=" : "==") +
                     " (unsigned int)(" + y + "))";
        }
        s += ") ? 1u : 0u)";
        ex[0] = s;
        break;
    }
    case nir_op_iadd: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") + (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_isub: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") - (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_imul: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") * (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_iand: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") & (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_ior: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") | (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_ixor: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") ^ (unsigned int)(" + SC(1, c) + "))";
        break;
    }
    case nir_op_inot: {
        if (dk == K_B) {
            K ik = K_B;
            for (int c = 0; c < n; c++)
                ex[c] = "(((unsigned int)(" + SC(0, c) + ") == 0u) ? 1u : 0u)";
        } else {
            K ik = K_U;
            for (int c = 0; c < n; c++)
                ex[c] = "(~(unsigned int)(" + SC(0, c) + "))";
        }
        break;
    }
    case nir_op_ineg: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "(0u - (unsigned int)(" + SC(0, c) + "))";
        break;
    }
    case nir_op_iabs: {
        K ik = K_U;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c);
            ex[c] = "((int)(" + x + ") < 0 ? (unsigned int)(-(int)(" + x + ")) : (unsigned int)(" + x + "))";
        }
        break;
    }
    case nir_op_ishl: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") << ((unsigned int)(" + SC(1, c) + ") & 31u))";
        break;
    }
    case nir_op_ishr: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)((int)(" + SC(0, c) + ") >> ((unsigned int)(" + SC(1, c) + ") & 31u)))";
        break;
    }
    case nir_op_ushr: {
        K ik = K_U;
        for (int c = 0; c < n; c++)
            ex[c] = "((unsigned int)(" + SC(0, c) + ") >> ((unsigned int)(" + SC(1, c) + ") & 31u))";
        break;
    }
    case nir_op_umin: case nir_op_umax: case nir_op_imin: case nir_op_imax:
    case nir_op_udiv: case nir_op_umod: case nir_op_idiv: case nir_op_irem:
    case nir_op_imod: {
        K ik = K_U;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c), y = SC(1, c);
            switch (a->op) {
            case nir_op_umin: ex[c] = "((unsigned int)(" + x + ") < (unsigned int)(" + y + ") ? (unsigned int)(" + x + ") : (unsigned int)(" + y + "))"; break;
            case nir_op_umax: ex[c] = "((unsigned int)(" + x + ") > (unsigned int)(" + y + ") ? (unsigned int)(" + x + ") : (unsigned int)(" + y + "))"; break;
            case nir_op_imin: ex[c] = "((int)(" + x + ") < (int)(" + y + ") ? (unsigned int)(int)(" + x + ") : (unsigned int)(int)(" + y + "))"; break;
            case nir_op_imax: ex[c] = "((int)(" + x + ") > (int)(" + y + ") ? (unsigned int)(int)(" + x + ") : (unsigned int)(int)(" + y + "))"; break;
            case nir_op_udiv: ex[c] = "((unsigned int)(" + y + ") ? ((unsigned int)(" + x + ") / (unsigned int)(" + y + ")) : 0u)"; break;
            case nir_op_umod: ex[c] = "((unsigned int)(" + y + ") ? ((unsigned int)(" + x + ") % (unsigned int)(" + y + ")) : 0u)"; break;
            case nir_op_idiv: ex[c] = "((int)(" + y + ") ? (unsigned int)((int)(" + x + ") / (int)(" + y + ")) : 0u)"; break;
            case nir_op_irem: ex[c] = "((int)(" + y + ") ? (unsigned int)((int)(" + x + ") % (int)(" + y + ")) : 0u)"; break;
            default: ex[c] = "((int)(" + y + ") ? (unsigned int)(((int)(" + x + ") % (int)(" + y + ") + (int)(" + y + ")) % (int)(" + y + ")) : 0u)"; break;
            }
        }
        break;
    }
    case nir_op_seq: case nir_op_sne: case nir_op_slt: case nir_op_sge: {
        K ik = K_F;
        for (int c = 0; c < n; c++) {
            std::string x = SC(0, c), y = SC(1, c);
            const char *opd = a->op == nir_op_slt ? " < " : a->op == nir_op_sge ? " >= " :
                              a->op == nir_op_seq ? " == " : " != ";
            ex[c] = "((" + x + opd + y + ") ? 1.0f : 0.0f)";
        }
        break;
    }
    default:
        fail(e, "unsupported alu op %s (%d)", nir_op_infos[a->op].name, (int)a->op);
        return;
    }
#undef SC
    if (e->failed) return;
    if (n == 1) {
        fprintf(e->out, "  %s = %s;\n", var(d).c_str(), ex[0].c_str());
        return;
    }
    const char *mk = (dk == K_F) ? "make_float" : "make_uint";
    fprintf(e->out, "  %s = %s%d(", var(d).c_str(), mk, n);
    for (int c = 0; c < n; c++)
        fprintf(e->out, "%s(%s)", c ? ", " : "", ex[c].c_str());
    fprintf(e->out, ");\n");
}

static void emit_intrinsic(Emitter *e, nir_intrinsic_instr *intr)
{
    nir_def *d = nir_instr_def(&intr->instr);
    int op = intr->intrinsic;
    int n = d ? d->num_components : 0;
    switch (op) {
    case nir_intrinsic_load_uniform: {
        if (!d) return;
        K k = e->kind[d];
        unsigned base = (unsigned)nir_intrinsic_base(intr);
        nir_src os = intr->src[0];
        uint32_t oc = 0;
        std::string offe;
        if (def_const_u32(os.ssa, &oc)) {
            char b[64];
            snprintf(b, sizeof(b), "%lluULL", (unsigned long long)(base + oc));
            offe = b;
        } else {
            char b[160];
            snprintf(b, sizeof(b), "(%lluULL + (unsigned long long)(unsigned int)(%s))",
                     (unsigned long long)base,
                     expr_of(e, os.ssa, 0, K_U).c_str());
            offe = b;
        }
        const char *ct = (k == K_F) ? "float" : "unsigned int";
        if (n == 1) {
            fprintf(e->out, "  %s = *(%s*)(_unif + %s);\n", var(d).c_str(), ct, offe.c_str());
        } else {
            fprintf(e->out, "  {\n    const char* _a = _unif + %s;\n", offe.c_str());
            for (int c = 0; c < n; c++)
                fprintf(e->out, "    %s = *(%s*)(_a + %d);\n",
                        comp_of(d, c).c_str(), ct, c * 4);
            fprintf(e->out, "  }\n");
        }
        return;
    }
    case nir_intrinsic_load_ssbo: {
        if (!d) return;
        K k = e->kind[d];
        uint32_t blk = 0;
        if (!def_const_u32(intr->src[0].ssa, &blk)) {
            fail(e, "load ssbo non-const block"); return;
        }
        if (blk >= e->nssbo) { fail(e, "ssbo block %u >= %u", blk, e->nssbo); return; }
        uint32_t binding = e->bindmap[blk];
        nir_src os = intr->src[1];
        uint32_t oc = 0;
        std::string offe;
        if (def_const_u32(os.ssa, &oc)) {
            char b[64];
            snprintf(b, sizeof(b), "%lluULL", (unsigned long long)oc);
            offe = b;
        } else {
            char b[160];
            snprintf(b, sizeof(b), "(unsigned long long)(unsigned int)(%s)",
                     expr_of(e, os.ssa, 0, K_U).c_str());
            offe = b;
        }
        const char *ct = (k == K_F) ? "float" : "unsigned int";
        if (n == 1) {
            fprintf(e->out, "  %s = *(%s*)(_ssbo_b[%u] + %s);\n",
                    var(d).c_str(), ct, binding, offe.c_str());
        } else {
            fprintf(e->out, "  {\n    const char* _a = (const char*)(_ssbo_b[%u] + %s);\n",
                    binding, offe.c_str());
            for (int c = 0; c < n; c++)
                fprintf(e->out, "    %s = *(%s*)(_a + %d);\n",
                        comp_of(d, c).c_str(), ct, c * 4);
            fprintf(e->out, "  }\n");
        }
        return;
    }
    case nir_intrinsic_store_ssbo: {
        uint32_t blk = 0;
        if (!def_const_u32(intr->src[1].ssa, &blk)) {
            fail(e, "store ssbo non-const block"); return;
        }
        if (blk >= e->nssbo) { fail(e, "store ssbo block %u >= %u", blk, e->nssbo); return; }
        uint32_t binding = e->bindmap[blk];
        nir_src os = intr->src[2];
        uint32_t oc = 0;
        std::string offe;
        if (def_const_u32(os.ssa, &oc)) {
            char b[64];
            snprintf(b, sizeof(b), "%lluULL", (unsigned long long)oc);
            offe = b;
        } else {
            char b[160];
            snprintf(b, sizeof(b), "(unsigned long long)(unsigned int)(%s)",
                     expr_of(e, os.ssa, 0, K_U).c_str());
            offe = b;
        }
        nir_def *val = intr->src[0].ssa;
        K vk = e->kind[val];
        unsigned wm = nir_intrinsic_write_mask(intr);
        fprintf(e->out, "  {\n    char* _a = (char*)(_ssbo_b[%u] + %s);\n", binding, offe.c_str());
        for (int c = 0; c < val->num_components && c < 4; c++) {
            if (!(wm & (1u << c))) continue;
            std::string ex = expr_of(e, val, c, vk);
            if (vk == K_F)
                fprintf(e->out, "    *(unsigned int*)(_a + %d) = __float_as_uint(%s);\n",
                        c * 4, ex.c_str());
            else
                fprintf(e->out, "    *(unsigned int*)(_a + %d) = (unsigned int)(%s);\n",
                        c * 4, ex.c_str());
        }
        fprintf(e->out, "  }\n");
        return;
    }
    case nir_intrinsic_ssbo_atomic: {
        if (!d) return;
        uint32_t blk = 0;
        if (!def_const_u32(intr->src[0].ssa, &blk)) {
            fail(e, "atomic ssbo non-const block"); return;
        }
        if (blk >= e->nssbo) { fail(e, "ssbo block %u >= %u", blk, e->nssbo); return; }
        uint32_t binding = e->bindmap[blk];
        std::string offe;
        uint32_t oc = 0;
        if (def_const_u32(intr->src[1].ssa, &oc)) {
            char b[64];
            snprintf(b, sizeof(b), "%lluULL", (unsigned long long)oc);
            offe = b;
        } else {
            char b[160];
            snprintf(b, sizeof(b), "(unsigned long long)(unsigned int)(%s)",
                     expr_of(e, intr->src[1].ssa, 0, K_U).c_str());
            offe = b;
        }
        std::string ve = expr_of(e, intr->src[2].ssa, 0, K_U);
        static const char *fn = NULL;
        switch (nir_intrinsic_atomic_op(intr)) {
        case nir_atomic_op_umin: fn = "atomicMin"; break;
        case nir_atomic_op_umax: fn = "atomicMax"; break;
        case nir_atomic_op_iadd: fn = "atomicAdd"; break;
        case nir_atomic_op_iand: fn = "atomicAnd"; break;
        case nir_atomic_op_ior:  fn = "atomicOr"; break;
        case nir_atomic_op_ixor: fn = "atomicXor"; break;
        case nir_atomic_op_xchg: fn = "atomicExch"; break;
        default: fail(e, "unsupported atomic op %d", (int)nir_intrinsic_atomic_op(intr)); return;
        }
        fprintf(e->out, "  %s = (unsigned int)%s((unsigned int*)(_ssbo_b[%u] + %s), (unsigned int)(%s));\n",
                var(d).c_str(), fn, binding, offe.c_str(), ve.c_str());
        return;
    }
    case nir_intrinsic_load_global_invocation_id: {
        static const char *ax[] = { "x", "y", "z" };
        for (int c = 0; c < n && c < 3; c++)
            fprintf(e->out, "  %s = (unsigned int)(blockIdx.%s * blockDim.%s + threadIdx.%s);\n",
                    comp_of(d, c).c_str(), ax[c], ax[c], ax[c]);
        return;
    }
    case nir_intrinsic_load_local_invocation_id: {
        static const char *ax[] = { "x", "y", "z" };
        for (int c = 0; c < n && c < 3; c++)
            fprintf(e->out, "  %s = (unsigned int)threadIdx.%s;\n",
                    comp_of(d, c).c_str(), ax[c]);
        return;
    }
    case nir_intrinsic_load_workgroup_id: {
        static const char *ax[] = { "x", "y", "z" };
        for (int c = 0; c < n && c < 3; c++)
            fprintf(e->out, "  %s = (unsigned int)blockIdx.%s;\n",
                    comp_of(d, c).c_str(), ax[c]);
        return;
    }
    case nir_intrinsic_load_num_workgroups: {
        static const char *ax[] = { "x", "y", "z" };
        for (int c = 0; c < n && c < 3; c++)
            fprintf(e->out, "  %s = (unsigned int)gridDim.%s;\n",
                    comp_of(d, c).c_str(), ax[c]);
        return;
    }
    case nir_intrinsic_load_local_invocation_index:
        fprintf(e->out, "  %s = (unsigned int)((threadIdx.z * blockDim.y + threadIdx.y) * blockDim.x + threadIdx.x);\n",
                var(d).c_str());
        return;
    default:
        fail(e, "unsupported intrinsic %s (%d)",
             nir_intrinsic_infos[op].name ? nir_intrinsic_infos[op].name : "?", op);
        return;
    }
}

static void emit_tex(Emitter *e, nir_tex_instr *tex)
{
    nir_def *d = nir_instr_def(&tex->instr);
    if (!d) return;
    if (tex->op != nir_texop_tex) { fail(e, "unsupported tex op %d", tex->op); return; }
    if (tex->sampler_dim != GLSL_SAMPLER_DIM_2D || tex->is_array || tex->is_shadow) {
        fail(e, "unsupported sampler shape");
        return;
    }
    int ci = nir_tex_instr_src_index(tex, nir_tex_src_coord);
    if (ci < 0) { fail(e, "tex coord missing"); return; }
    nir_def *coord = tex->src[ci].src.ssa;
    if (coord->num_components < 2) { fail(e, "tex coord < 2 comps"); return; }
    std::string u = expr_of(e, coord, 0, K_F);
    std::string v = expr_of(e, coord, 1, K_F);
    fprintf(e->out, "  %s = pgl_tex2d(tex_tbl, %d, %s, %s);\n",
            var(d).c_str(), (int)tex->sampler_index, u.c_str(), v.c_str());
}

static nir_block *first_block_of_list(exec_list *list)
{
    foreach_list_typed(nir_cf_node, node, node, list) {
        if (node->type == nir_cf_node_block)
            return nir_cf_node_as_block(node);
        if (node->type == nir_cf_node_if) {
            nir_if *ifs = nir_cf_node_as_if(node);
            nir_block *b = first_block_of_list(&ifs->then_list);
            if (!b) b = first_block_of_list(&ifs->else_list);
            return b;
        }
        if (node->type == nir_cf_node_loop) {
            nir_loop *lp = nir_cf_node_as_loop(node);
            return first_block_of_list(&lp->body);
        }
    }
    return NULL;
}

static nir_block *entry_block_of_node(nir_cf_node *node)
{
    if (node->type == nir_cf_node_block)
        return nir_cf_node_as_block(node);
    if (node->type == nir_cf_node_if) {
        nir_if *ifs = nir_cf_node_as_if(node);
        nir_block *b = first_block_of_list(&ifs->then_list);
        if (!b) b = first_block_of_list(&ifs->else_list);
        return b;
    }
    if (node->type == nir_cf_node_loop) {
        nir_loop *lp = nir_cf_node_as_loop(node);
        return first_block_of_list(&lp->body);
    }
    return NULL;
}

static bool emit_phi_edge(Emitter *e, nir_block *from, nir_block *to)
{
    struct Copy { nir_def *dst; int dc; nir_def *src; int sc; K k; };
    std::vector<Copy> copies;
    if (!from || !to)
        return true;
    nir_foreach_instr(instr, to) {
        if (instr->type != nir_instr_type_phi)
            break;
        nir_phi_instr *phi = nir_instr_as_phi(instr);
        nir_def *d = nir_instr_def(&phi->instr);
        if (!d || d->num_components > 4) { fail(e, "bad phi"); return false; }
        K dk = e->kind[d];
        nir_foreach_phi_src(ps, phi) {
            if (ps->pred != from)
                continue;
            for (int c = 0; c < d->num_components; c++)
                copies.push_back(Copy{d, c, ps->src.ssa, c, dk});
        }
    }
    if (copies.empty())
        return true;
    bool hazard = false;
    for (size_t i = 0; i < copies.size() && !hazard; i++)
        for (size_t j = 0; j < copies.size(); j++)
            if (copies[i].src == copies[j].dst) { hazard = true; break; }
    if (!hazard) {
        for (size_t i = 0; i < copies.size(); i++) {
            Copy &cp = copies[i];
            std::string ex = expr_of(e, cp.src, cp.sc, cp.k);
            if (cp.dst->num_components == 1)
                fprintf(e->out, "  %s = %s;\n", var(cp.dst).c_str(), ex.c_str());
            else
                fprintf(e->out, "  %s = %s;\n", comp_of(cp.dst, cp.dc).c_str(), ex.c_str());
        }
    } else {
        std::vector<std::string> tmps(copies.size());
        fprintf(e->out, "  {\n");
        for (size_t i = 0; i < copies.size(); i++) {
            char nm[32];
            snprintf(nm, sizeof(nm), "_p%zu", i);
            tmps[i] = nm;
            Copy &cp = copies[i];
            std::string ex = expr_of(e, cp.src, cp.sc, cp.k);
            fprintf(e->out, "    %s %s = %s;\n", ctype(cp.k, 1).c_str(), nm, ex.c_str());
        }
        for (size_t i = 0; i < copies.size(); i++) {
            Copy &cp = copies[i];
            if (cp.dst->num_components == 1)
                fprintf(e->out, "    %s = %s;\n", var(cp.dst).c_str(), tmps[i].c_str());
            else
                fprintf(e->out, "    %s = %s;\n", comp_of(cp.dst, cp.dc).c_str(), tmps[i].c_str());
        }
        fprintf(e->out, "  }\n");
    }
    return !e->failed;
}

static bool emit_block_instrs(Emitter *e, nir_block *b, bool *terminated)
{
    *terminated = false;
    nir_foreach_instr(instr, b) {
        switch (instr->type) {
        case nir_instr_type_phi:
            break;
        case nir_instr_type_alu:
            emit_alu(e, nir_instr_as_alu(instr));
            break;
        case nir_instr_type_load_const:
        case nir_instr_type_undef:
            break; /* inlined at use sites */
        case nir_instr_type_intrinsic:
            emit_intrinsic(e, nir_instr_as_intrinsic(instr));
            break;
        case nir_instr_type_tex:
            emit_tex(e, nir_instr_as_tex(instr));
            break;
        case nir_instr_type_jump: {
            nir_jump_instr *j = nir_instr_as_jump(instr);
            if (j->type == nir_jump_return) {
                fprintf(e->out, "  return;\n");
                *terminated = true;
            } else if (j->type == nir_jump_break) {
                if (e->loops.empty()) { fail(e, "break outside loop"); return false; }
                Emitter::LoopCtx &lc = e->loops.back();
                if (!emit_phi_edge(e, b, lc.brk_blk)) return false;
                fprintf(e->out, "  goto L%d;\n", lc.brk_label);
                *terminated = true;
            } else if (j->type == nir_jump_continue) {
                if (e->loops.empty()) { fail(e, "continue outside loop"); return false; }
                Emitter::LoopCtx &lc = e->loops.back();
                if (!emit_phi_edge(e, b, lc.cont_blk)) return false;
                fprintf(e->out, "  goto L%d;\n", lc.cont_label);
                *terminated = true;
            } else {
                fail(e, "unsupported jump type %d", j->type);
                return false;
            }
            break;
        }
        default:
            fail(e, "unsupported instr type %d", instr->type);
            return false;
        }
        if (e->failed)
            return false;
    }
    return true;
}

static bool emit_cf_list(Emitter *e, exec_list *list, nir_block *cont_blk, int cont_label)
{
    std::vector<nir_cf_node *> nodes;
    foreach_list_typed(nir_cf_node, node, node, list)
        nodes.push_back(node);

    for (size_t i = 0; i < nodes.size(); i++) {
        nir_cf_node *node = nodes[i];
        nir_block *next_blk = (i + 1 < nodes.size()) ? entry_block_of_node(nodes[i + 1]) : NULL;
        int next_label = next_blk ? e->bid[next_blk] : cont_label;

        if (node->type == nir_cf_node_block) {
            nir_block *b = nir_cf_node_as_block(node);
            fprintf(e->out, "  L%d: ;\n", e->bid[b]);
            bool term = false;
            if (!emit_block_instrs(e, b, &term)) return false;
            if (!term) {
                if (i + 1 < nodes.size() && nodes[i + 1]->type == nir_cf_node_if) {
                    nir_if *ifs = nir_cf_node_as_if(nodes[i + 1]);
                    nir_def *cond = ifs->condition.ssa;
                    nir_block *tl = first_block_of_list(&ifs->then_list);
                    nir_block *el = first_block_of_list(&ifs->else_list);
                    nir_block *after = (i + 2 < nodes.size())
                        ? entry_block_of_node(nodes[i + 2]) : NULL;
                    nir_block *after_blk = after ? after : cont_blk;
                    int after_l = after ? e->bid[after] : cont_label;
                    nir_block *tl_blk = tl ? tl : after_blk;
                    nir_block *el_blk = el ? el : after_blk;
                    int tl_l = tl ? e->bid[tl] : after_l;
                    int el_l = el ? e->bid[el] : after_l;
                    std::string cex = expr_of(e, cond, 0, K_B);
                    fprintf(e->out, "  if ((%s) != 0u) {\n", cex.c_str());
                    if (!emit_phi_edge(e, b, tl_blk)) return false;
                    fprintf(e->out, "    goto L%d;\n  } else {\n", tl_l);
                    if (!emit_phi_edge(e, b, el_blk)) return false;
                    fprintf(e->out, "    goto L%d;\n  }\n", el_l);
                } else {
                    nir_block *target = next_blk ? next_blk : cont_blk;
                    if (!emit_phi_edge(e, b, target)) return false;
                    fprintf(e->out, "  goto L%d;\n", next_label);
                }
            }
        } else if (node->type == nir_cf_node_if) {
            nir_if *ifs = nir_cf_node_as_if(node);
            nir_block *after = (i + 1 < nodes.size())
                ? entry_block_of_node(nodes[i + 1]) : NULL;
            nir_block *after_blk = after ? after : cont_blk;
            int after_l = after ? e->bid[after] : cont_label;
            if (!emit_cf_list(e, &ifs->then_list, after_blk, after_l)) return false;
            if (!emit_cf_list(e, &ifs->else_list, after_blk, after_l)) return false;
        } else if (node->type == nir_cf_node_loop) {
            nir_loop *lp = nir_cf_node_as_loop(node);
            nir_block *hdr = first_block_of_list(&lp->body);
            if (!hdr) { fail(e, "empty loop"); return false; }
            nir_block *after = (i + 1 < nodes.size())
                ? entry_block_of_node(nodes[i + 1]) : NULL;
            nir_block *brk_blk = after ? after : cont_blk;
            int brk_label = after ? e->bid[after] : cont_label;
            Emitter::LoopCtx lc;
            lc.cont_blk = hdr; lc.cont_label = e->bid[hdr];
            lc.brk_blk = brk_blk; lc.brk_label = brk_label;
            e->loops.push_back(lc);
            bool ok = emit_cf_list(e, &lp->body, hdr, e->bid[hdr]);
            e->loops.pop_back();
            if (!ok) return false;
        } else {
            fail(e, "unsupported cf node %d", node->type);
            return false;
        }
    }
    return !e->failed;
}

static const char prelude[] =
"/* Generated by glsl2cu (NIR -> CUDA C). Do not edit. */\n"
"typedef unsigned int u32;\n"
"typedef unsigned long long u64;\n"
"typedef struct { u64 base; u32 w, h, stride, face_stride; u32 linear; u32 depth; } PglTexDesc;\n"
"__device__ __forceinline__ float4 pgl_tex2d(u64 tex_tbl, int unit, float u, float v)\n"
"{\n"
"    const PglTexDesc* td = &((const PglTexDesc*)tex_tbl)[unit];\n"
"    u32 w = td->w, h = td->h, sw = td->stride >> 2;\n"
"    if (w == 0 || h == 0) return make_float4(0.0f, 0.0f, 0.0f, 0.0f);\n"
"    const u32* px = (const u32*)td->base;\n"
"    float4 o;\n"
"    if (td->linear) {\n"
"        float fx = u * (float)w - 0.5f, fy = v * (float)h - 0.5f;\n"
"        float f0x = floorf(fx), f0y = floorf(fy);\n"
"        float ax = fx - f0x, ay = fy - f0y;\n"
"        int x0 = (int)f0x, y0 = (int)f0y;\n"
"        int xa = x0 % (int)w; if (xa < 0) xa += (int)w;\n"
"        int xb = (x0 + 1) % (int)w; if (xb < 0) xb += (int)w;\n"
"        int ya = y0 % (int)h; if (ya < 0) ya += (int)h;\n"
"        int yb = (y0 + 1) % (int)h; if (yb < 0) yb += (int)h;\n"
"        u32 q00 = px[ya * sw + xa], q10 = px[ya * sw + xb];\n"
"        u32 q01 = px[yb * sw + xa], q11 = px[yb * sw + xb];\n"
"        float c[4];\n"
"        for (int i = 0; i < 4; i++) {\n"
"            int sh = (i == 3) ? 24 : (16 - 8 * i);\n"
"            float t0 = (float)((q00 >> sh) & 255u) / 255.0f;\n"
"            float t1 = (float)((q10 >> sh) & 255u) / 255.0f;\n"
"            float t2 = (float)((q01 >> sh) & 255u) / 255.0f;\n"
"            float t3 = (float)((q11 >> sh) & 255u) / 255.0f;\n"
"            float top = t0 + (t1 - t0) * ax, bot = t2 + (t3 - t2) * ax;\n"
"            c[i] = top + (bot - top) * ay;\n"
"        }\n"
"        o = make_float4(c[0], c[1], c[2], c[3]);\n"
"    } else {\n"
"        int x = (int)floorf(u * (float)w);\n"
"        int y = (int)floorf(v * (float)h);\n"
"        x %= (int)w; if (x < 0) x += (int)w;\n"
"        y %= (int)h; if (y < 0) y += (int)h;\n"
"        u32 q = px[y * sw + x];\n"
"        o = make_float4((float)((q >> 16) & 255u) / 255.0f,\n"
"                        (float)((q >> 8) & 255u) / 255.0f,\n"
"                        (float)(q & 255u) / 255.0f,\n"
"                        (float)((q >> 24) & 255u) / 255.0f);\n"
"    }\n"
"    return o;\n"
"}\n";

static bool nir_to_cuda(Emitter *e, FILE *out, char *log, size_t logsz)
{
    nir_function_impl *impl = nir_shader_get_entrypoint(e->nir);
    if (!impl) { snprintf(log, logsz, "no entrypoint impl"); return false; }

    std::vector<nir_block *> blocks;
    nir_foreach_block(b, impl) {
        e->bid[b] = (int)blocks.size();
        blocks.push_back(b);
        nir_foreach_instr(instr, b) {
            nir_def *d = nir_instr_def(instr);
            if (d) e->defs.push_back(d);
        }
    }
    resolve_kinds(e);

    fputs(prelude, out);
    {
        unsigned bs = e->nir->info.workgroup_size[0] *
                      e->nir->info.workgroup_size[1] *
                      e->nir->info.workgroup_size[2];
        unsigned mb = e->min_blocks ? e->min_blocks : (bs ? (640u / bs) : 1u);
        if (mb < 1u) mb = 1u;
        if (mb > 32u) mb = 32u;
        if (!bs) bs = 1;
        fprintf(out, "extern \"C\" __global__ __launch_bounds__(%u, %u) void pgl_cs(u64 ssbo_tbl, u64 unif_ptr, u64 tex_tbl)\n{\n",
                bs, mb);
    }
    fprintf(out, "  const char* _unif = (const char*)unif_ptr;\n");
    fprintf(out, "  u64 _ssbo_b[%u];\n", e->nssbo ? e->nssbo : 1u);
    if (e->nssbo)
        fprintf(out, "  { const u64* _t = (const u64*)ssbo_tbl; for (int _i = 0; _i < %u; _i++) _ssbo_b[_i] = _t[_i]; }\n",
                e->nssbo);
    fprintf(out, "  (void)_unif; (void)_ssbo_b; (void)tex_tbl;\n");

    std::unordered_map<nir_def *, int> seen;
    for (size_t i = 0; i < e->defs.size(); i++) {
        nir_def *d = e->defs[i];
        if (seen.count(d)) continue;
        seen[d] = 1;
        if (is_fconst(d, NULL) || is_undef(d)) continue;
        if (d->num_components > 4 || d->bit_size != 32) {
            snprintf(log, logsz, "unsupported def bits=%u comps=%u",
                     d->bit_size, d->num_components);
            return false;
        }
        fprintf(out, "  %s %s;\n", ctype(e->kind[d], d->num_components).c_str(),
                var(d).c_str());
    }

    int end_label = (int)blocks.size();
    if (!emit_cf_list(e, &impl->body, NULL, end_label)) {
        snprintf(log, logsz, "emit failed: %s", e->msg);
        return false;
    }
    fprintf(out, "  L%d: ;\n  return;\n}\n", end_label);
    return true;
}

int main(int argc, char **argv)
{
    const char *mode = NULL, *path = NULL;
    int print_nir = 0, meta = 0;
    unsigned lx = 0, ly = 0, lz = 0, minblocks = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--fragment")) { mode = "fragment"; path = argv[++i]; }
        else if (!strcmp(argv[i], "--raw")) { mode = "raw"; path = argv[++i]; }
        else if (!strcmp(argv[i], "--print-nir")) print_nir = 1;
        else if (!strcmp(argv[i], "--meta")) meta = 1;
        else if (!strcmp(argv[i], "--minblocks") && i + 1 < argc) {
            minblocks = (unsigned)strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--local") && i + 3 < argc) {
            lx = (unsigned)strtoul(argv[++i], NULL, 0);
            ly = (unsigned)strtoul(argv[++i], NULL, 0);
            lz = (unsigned)strtoul(argv[++i], NULL, 0);
        }
    }
    if (!mode || !path) {
        fprintf(stderr, "usage: nir2cu --fragment|--raw <file> [--print-nir] [--meta]\n");
        return 2;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "open %s failed\n", path); return 2; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *src = (char *)malloc((size_t)sz + 1);
    if (fread(src, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); return 2; }
    fclose(f);
    src[sz] = 0;

    char *cs_src = NULL;
    if (!strcmp(mode, "fragment")) {
        cs_src = pglc_fe_fragment_to_compute_source(src);
        if (!cs_src) { fprintf(stderr, "wrap failed\n"); return 1; }
    } else {
        cs_src = strdup(src);
    }

    struct nir_shader_compiler_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.lower_fpow = false;
    opts.lower_fdiv = false;
    opts.lower_fmod = true;
    opts.lower_fsqrt = true;
    opts.lower_bitops = true;
    opts.lower_pack_64_2x32 = true;
    opts.lower_extract_word = true;
    opts.lower_insert_word = true;
    opts.has_fused_comp_and_csel = true;
    opts.has_tanh = true;
    opts.has_imul24 = true;
    opts.has_isub = true;
    opts.max_unroll_iterations = 0;
    opts.max_unroll_iterations_aggressive = 0;

    struct pglc_fe_shaders *sh = NULL;
    char log[4096];
    log[0] = 0;
    if (!pglc_fe_compile_compute(cs_src, &opts, &sh, log, sizeof(log))) {
        fprintf(stderr, "compile failed: %s\n", log);
        return 1;
    }
    nir_shader *nir = pglc_fe_nir(sh, PGLC_STAGE_COMPUTE);
    if (!nir) { fprintf(stderr, "no CS NIR\n"); return 1; }

    if (lx && ly && lz) {
        nir->info.workgroup_size[0] = lx;
        nir->info.workgroup_size[1] = ly;
        nir->info.workgroup_size[2] = lz;
    }

    {
        nir_lower_compute_system_values_options sv;
        memset(&sv, 0, sizeof(sv));
        sv.has_base_global_invocation_id = false;
        sv.has_base_workgroup_id = false;
        sv.global_id_is_32bit = true;
        sv.lower_cs_local_id_to_index = false;
        (void)nir_lower_system_values(nir);
        (void)nir_lower_compute_system_values(nir, &sv);
        (void)nir_lower_bool_to_int32(nir);
        (void)nir_opt_algebraic(nir);
        (void)nir_opt_constant_folding(nir);
        (void)nir_opt_dce(nir);
    }

    if (print_nir) {
        nir_print_shader(nir, stdout);
        pglc_fe_shaders_free(sh);
        return 0;
    }

    Emitter e;
    e.min_blocks = minblocks;
    e.failed = 0;
    e.msg[0] = 0;
    e.out = stdout;
    e.nir = nir;
    e.sh = sh;
    e.nssbo = pglc_fe_num_ssbos(sh);
    e.failed = 0;
    e.msg[0] = 0;
    memset(e.bindmap, 0, sizeof(e.bindmap));
    if (e.nssbo > 32) { fprintf(stderr, "too many ssbos\n"); return 1; }
    for (uint32_t i = 0; i < e.nssbo; i++)
        e.bindmap[i] = pglc_fe_ssbo_binding(sh, i);

    struct pglc_stage st;
    memset(&st, 0, sizeof(st));
    if (!pglc_fe_build_uniform_bindings(nir, &st)) {
        fprintf(stderr, "uniform reflection failed\n");
        return 1;
    }

    if (meta) {
        unsigned lx = nir->info.workgroup_size[0];
        unsigned ly = nir->info.workgroup_size[1];
        unsigned lz = nir->info.workgroup_size[2];
        printf("local %u %u %u\n", lx, ly, lz);
        printf("unif_dwords %u\n", st.uniform_blob_dwords);
        printf("num_uniforms %u\n", st.num_uniform_bindings);
        for (uint32_t i = 0; i < st.num_uniform_bindings; i++)
            printf("unif %s %u %u\n", st.uniform_bindings[i].name,
                   st.uniform_bindings[i].dword_offset,
                   st.uniform_bindings[i].num_components);
        printf("num_ssbo %u\n", e.nssbo);
        for (uint32_t i = 0; i < e.nssbo; i++)
            printf("ssbo %u -> binding %u\n", i, e.bindmap[i]);
        {
            uint32_t rmask = 0;
            nir_function_impl *impl2 = nir_shader_get_entrypoint(nir);
            nir_foreach_block(b2, impl2) {
                nir_foreach_instr(instr2, b2) {
                    if (instr2->type == nir_instr_type_intrinsic) {
                        nir_intrinsic_instr *in2 = nir_instr_as_intrinsic(instr2);
                        if (in2->intrinsic == nir_intrinsic_load_ssbo) {
                            uint32_t blk = (uint32_t)nir_src_comp_as_uint(in2->src[0], 0);
                            if (blk < 32)
                                rmask |= 1u << e.bindmap[blk];
                        }
                    }
                }
            }
            printf("ssbo_read_mask %u\n", rmask);
        }
        unsigned tmask = 0;
        nir_function_impl *impl = nir_shader_get_entrypoint(nir);
        nir_foreach_block(b, impl) {
            nir_foreach_instr(instr, b) {
                if (instr->type == nir_instr_type_tex) {
                    nir_tex_instr *tx = nir_instr_as_tex(instr);
                    if (tx->sampler_index < 32)
                        tmask |= 1u << tx->sampler_index;
                }
            }
        }
        printf("tex_mask %u\n", tmask);
        return 0;
    }

    if (!nir_to_cuda(&e, stdout, log, sizeof(log))) {
        fprintf(stderr, "emit failed: %s\n", log);
        return 1;
    }
    return 0;
}
