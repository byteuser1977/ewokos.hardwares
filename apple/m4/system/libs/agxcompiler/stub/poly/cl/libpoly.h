/* Host compute-only stub of the generated poly/cl/libpoly.h (OpenCL-derived,
 * graphics-only). The two vertex-ID helpers are referenced solely by the
 * graphics XFB lowering in agx_compile_apple9.c; compute never reaches them. */
#ifndef LIBPOLY_STUB_H
#define LIBPOLY_STUB_H

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

#ifdef __cplusplus
extern "C" {
#endif

nir_def *poly_vertex_id_for_line_class(nir_builder *b, nir_def *mode,
                                       nir_def *prim, nir_def *vert,
                                       nir_def *prims_per_instance);
nir_def *poly_vertex_id_for_tri_class(nir_builder *b, nir_def *mode,
                                      nir_def *prim, nir_def *vert,
                                      nir_def *flatshade_first);

#ifdef __cplusplus
}
#endif

#endif