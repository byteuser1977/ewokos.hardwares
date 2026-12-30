/* Graphics-only poly helpers: unreachable from the compute path. */
#include "poly/cl/libpoly.h"
#include <stdio.h>
#include <stdlib.h>

nir_def *
poly_vertex_id_for_line_class(nir_builder *b, nir_def *mode, nir_def *prim,
                              nir_def *vert, nir_def *prims_per_instance)
{
   fprintf(stderr, "poly_vertex_id_for_line_class: graphics-only stub\n");
   abort();
}

nir_def *
poly_vertex_id_for_tri_class(nir_builder *b, nir_def *mode, nir_def *prim,
                             nir_def *vert, nir_def *flatshade_first)
{
   fprintf(stderr, "poly_vertex_id_for_tri_class: graphics-only stub\n");
   abort();
}