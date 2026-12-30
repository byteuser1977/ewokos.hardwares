/* m4_pglc.c - the host-proven FE GLSL -> NIR -> Apple9 compute pipeline.
 * Port of .tmp/apple9_host/proof.c (52/74 kudacc ops_all kernels compile;
 * kllm reference mains byte-identical). See m4_pglc.h for the contract.
 */
#include "m4_pglc.h"

#include "pglcompiler_frontend.h"
#include "pglcompiler.h"
#include "agx_compile_apple9.h"
#include "compiler/nir/nir_builder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* FE's focused nir_opt_algebraic replacement (pglcompiler_algebraic.c) does
 * not carry the generic packing rules, so unpack_{unorm,snorm}_4x8 survive to
 * the backend. Expand them exactly as upstream nir_opt_algebraic.py does:
 *   unorm: u2f32(extract_u8(v,i)) * (1/255)
 *   snorm: clamp(i2f32(extract_i8(v,i)) * (1/127), -1, 1)
 * The vec4 result is scalarized later by agx_compile_apple9_tiny. */
static bool
lower_packing_4x8(nir_shader *nir)
{
   bool progress = false;
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_alu)
            continue;
         nir_alu_instr *alu = nir_instr_as_alu(instr);
         bool unorm = alu->op == nir_op_unpack_unorm_4x8;
         bool snorm = alu->op == nir_op_unpack_snorm_4x8;
         if (!unorm && !snorm)
            continue;
         nir_builder b = nir_builder_at(nir_before_instr(instr));
         nir_def *v = nir_ssa_for_alu_src(&b, alu, 0);
         nir_def *comp[4];
         for (unsigned i = 0; i < 4; ++i) {
            if (unorm) {
               nir_def *byte = nir_iand_imm(&b, nir_ushr_imm(&b, v, 8 * i), 0xff);
               comp[i] = nir_fmul_imm(&b, nir_u2f32(&b, byte), 1.0 / 255.0);
            } else {
               nir_def *ext = nir_ishr_imm(&b, nir_ishl_imm(&b, v, 24 - 8 * i), 24);
               nir_def *f = nir_fmul_imm(&b, nir_i2f32(&b, ext), 1.0 / 127.0);
               comp[i] = nir_fmin(&b, nir_imm_float(&b, 1.0),
                                  nir_fmax(&b, nir_imm_float(&b, -1.0), f));
            }
         }
         nir_def *vec = nir_vec4(&b, comp[0], comp[1], comp[2], comp[3]);
         nir_def_rewrite_uses(&alu->def, vec);
         nir_instr_remove(instr);
         progress = true;
      }
   }
   return progress;
}

/* The FE lowers buffer derefs to 64-bit address pairs, so a block index can
 * arrive as mov(vec2(const, offset).x) instead of a bare load_const (the
 * wrapper survives constant folding whenever the offset is dynamic). Chase
 * mov swizzles and vec components down to the defining constant so the
 * binding remap below never misses a wrapped index. */
static bool
const_buffer_index(nir_def *def, unsigned comp, uint32_t *out, unsigned depth)
{
   if (depth > 8)
      return false;
   nir_instr *instr = nir_def_instr(def);
   if (instr->type == nir_instr_type_load_const) {
      *out = nir_instr_as_load_const(instr)->value[comp].u32;
      return true;
   }
   if (instr->type != nir_instr_type_alu)
      return false;
   nir_alu_instr *alu = nir_instr_as_alu(instr);
   if (alu->op == nir_op_mov)
      return const_buffer_index(alu->src[0].src.ssa,
                                alu->src[0].swizzle[comp], out, depth + 1);
   switch (alu->op) {
   case nir_op_vec2: case nir_op_vec3: case nir_op_vec4:
   case nir_op_vec5: case nir_op_vec8: case nir_op_vec16:
      if (comp >= nir_op_infos[alu->op].num_inputs)
         return false;
      return const_buffer_index(alu->src[comp].src.ssa,
                                alu->src[comp].swizzle[0], out, depth + 1);
   default:
      return false;
   }
}

bool
m4_pglc_compile_compute(const char *src, unsigned version, bool is_es,
                        struct m4_pglc_shader *out, char *log, size_t logsz)
{
   memset(out, 0, sizeof(*out));
   struct pglc_fe_shaders *sh = NULL;
   if (!pglc_fe_compile_compute_profile(src, &agx_nir_options, version, is_es,
                                        16, 0, &sh, log, logsz))
      return false;
   nir_shader *nir = pglc_fe_nir(sh, PGLC_STAGE_COMPUTE);
   if (!nir) {
      pglc_fe_log_append(log, logsz, "m4: no compute stage\n");
      pglc_fe_shaders_free(sh);
      return false;
   }

   /* Uniform reflection must be snapshotted BEFORE uniforms-to-UBO lowering
    * (the pass consumes the nir_var_uniform variables). The lowered UBO keeps
    * the dense byte layout, so these dword offsets address the params page. */
   {
      struct pglc_stage st;
      memset(&st, 0, sizeof(st));
      if (!pglc_fe_build_uniform_bindings(nir, &st)) {
         pglc_fe_log_append(log, logsz, "m4: uniform reflection OOM\n");
         pglc_fe_shaders_free(sh);
         return false;
      }
      if (st.num_uniform_bindings > M4_PGLC_MAX_UNIFORMS) {
         pglc_fe_log_append(log, logsz, "m4: too many default uniforms\n");
         pglc_fe_stage_free_common(&st);
         pglc_fe_shaders_free(sh);
         return false;
      }
      out->num_uniforms = st.num_uniform_bindings;
      out->uniform_blob_dwords = st.uniform_blob_dwords;
      for (uint32_t i = 0; i < st.num_uniform_bindings; i++) {
         snprintf(out->uniforms[i].name, sizeof(out->uniforms[i].name),
                  "%s", st.uniform_bindings[i].name);
         out->uniforms[i].dword_offset = st.uniform_bindings[i].dword_offset;
         out->uniforms[i].num_components = st.uniform_bindings[i].num_components;
      }
      pglc_fe_stage_free_common(&st);
   }

   /* gallium st normally lowers sysval derefs before the driver; the FE
    * compute path leaves gl_WorkGroupID/gl_LocalInvocationID as derefs.
    * Apple9 has no base-workgroup/global offsets: fold them to zero. */
   nir_lower_system_values(nir);
   nir_lower_compute_system_values_options csv_opts = {0};
   nir_lower_compute_system_values(nir, &csv_opts);

   /* kudacc codegen emits kernel params + grid shape as DEFAULT-BLOCK uniforms
    * (load_uniform), which the Apple9 buffer subset does not accept. Lower them
    * to a UBO (dword-packed). The AGX runtime ABI binds the params UBO at
    * binding 3 (agx_dispatch_kllm: b==3 -> AGX_PARAMS_VA), so remap the lowered
    * default UBO (binding 0) to 3 below. Only run when default uniforms exist:
    * the pass also shifts explicit UBO bindings by +1 (kllm uses binding 3). */
   {
      bool has_uniform = false;
      nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_uniform) {
               has_uniform = true;
               break;
            }
         }
         if (has_uniform) break;
      }
      if (has_uniform)
         nir_lower_uniforms_to_ubo(nir, true, false);
   }

   /* FE emits ffma as an INTRINSIC (GA10B-local NIR extension); Apple9's
    * subset accepts the ALU nir_op_ffma. Convert before lowering. Likewise
    * kudacc codegen emits natural exp as the GA10B `expf` intrinsic; Apple9
    * has fexp2, so expf(x) -> fexp2(x * log2(e)). */
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic == nir_intrinsic_expf) {
            nir_builder b = nir_builder_at(nir_before_instr(instr));
            nir_def *x = intr->src[0].ssa;
            nir_def *r = nir_fexp2(&b, nir_fmul_imm(&b, x, 1.4426950408889634));
            nir_def_rewrite_uses(&intr->def, r);
            nir_instr_remove(instr);
            continue;
         }
         if (intr->intrinsic != nir_intrinsic_ffma)
            continue;
         nir_builder b = nir_builder_at(nir_before_instr(instr));
         nir_alu_instr *alu = nir_alu_instr_create(b.shader, nir_op_ffma);
         for (unsigned i = 0; i < 3; ++i) {
            alu->src[i].src = nir_src_for_ssa(intr->src[i].ssa);
            alu->src[i].swizzle[0] = 0;
         }
         nir_def_init(&alu->instr, &alu->def, 1, 32);
         nir_builder_instr_insert(&b, &alu->instr);
         nir_def_rewrite_uses(&intr->def, &alu->def);
         nir_instr_remove(instr);
      }
   }
   /* Driver-side ALU lowering the gallium st would do: packing ops, fpow,
    * fmod, ... per agx_nir_options (already installed by the FE). */
   nir_lower_alu(nir);
   lower_packing_4x8(nir);
   nir_opt_constant_folding(nir);
   nir_opt_dce(nir);

   /* The FE leaves LINKED block indices in load_ubo/load_ssbo; Apple9 and
    * the kuda runtime bind by DECLARED binding (layout(binding=N)). Remap
    * both: SSBOs via the FE table, UBOs via the nir var list order. */
   {
      uint32_t ubo_bind[32];
      unsigned ubo_count = 0;
      nir_foreach_variable_with_modes(var, nir, nir_var_mem_ubo) {
         if (ubo_count < 32)
            ubo_bind[ubo_count++] = var->data.binding;
      }
      nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            nir_def *idx = NULL;
            unsigned src_i = 0;
            uint32_t binding = 0;
            bool remap = false;
            if (intr->intrinsic == nir_intrinsic_load_ubo) {
               src_i = 0;
               idx = intr->src[0].ssa;
               uint32_t bi;
               if (const_buffer_index(idx, 0, &bi, 0)) {
                  if (bi < ubo_count) {
                     binding = ubo_bind[bi];
                     remap = true;
                  } else if (bi == 0) {
                     /* lowered default-block params UBO -> AGX params binding 3 */
                     binding = 3;
                     remap = true;
                  }
               }
            } else if (intr->intrinsic == nir_intrinsic_load_ssbo ||
                       intr->intrinsic == nir_intrinsic_store_ssbo ||
                       intr->intrinsic == nir_intrinsic_ssbo_atomic ||
                       intr->intrinsic == nir_intrinsic_ssbo_atomic_swap) {
               /* atomics carry the block index in src[0] like loads */
               src_i = intr->intrinsic == nir_intrinsic_store_ssbo ? 1 : 0;
               idx = intr->src[src_i].ssa;
               uint32_t bi;
               if (const_buffer_index(idx, 0, &bi, 0)) {
                  binding = pglc_fe_ssbo_binding(sh, bi);
                  remap = true;
               }
            }
            if (remap) {
               nir_builder b = nir_builder_at(nir_before_instr(instr));
               nir_src_rewrite(&intr->src[src_i], nir_imm_int(&b, binding));
            }
         }
      }
   }

   struct agx_shader_part part;
   struct agx_apple9_compute_profile profile;
   const char *reason = NULL;
   if (!agx_compile_apple9_tiny(nir, &part, &profile, &reason)) {
      char msg[256];
      snprintf(msg, sizeof(msg), "m4: Apple9 compile failed: %s\n",
               reason ? reason : "?");
      pglc_fe_log_append(log, logsz, msg);
      pglc_fe_shaders_free(sh);
      return false;
   }

   out->binary = (uint8_t *)part.binary;   /* malloc-backed, caller frees */
   out->binary_size = part.info.binary_size;
   out->main_offset = part.info.main_offset;
   out->main_size = part.info.main_size;
   out->profile = profile;
   pglc_fe_shaders_free(sh);
   return true;
}

void
m4_pglc_shader_free(struct m4_pglc_shader *s)
{
   free(s->binary);
   memset(s, 0, sizeof(*s));
}