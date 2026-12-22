/* gsge_mesh.h - MEGAMIX-MESH: the renderer's (gs_ge.c, Vita) interface for ready vertex arrays */
#pragma once
#include <stdint.h>
typedef struct { float ax, bx, ay, by, su, sv, z_scale; uint32_t z_max; int decal, fix; } GsMesh;
typedef struct { float x, y, z, u, v; uint32_t color; } GsMeshVert;
/* game's thread: context 1's mapping now; 0 = not for the mesh path */
int gsge_mesh_state(GsMesh *m) __attribute__((weak));
/* any thread: a whole GIF packet -> triangles; returns vertices, -1 = not a plain mesh, -2 = cap too small.
   *prim: 0xFFFFFFFF at first, then PRIM without the type (all packets of a mesh must agree) */
int gsge_mesh_convert(const GsMesh *m, const uint8_t *q, uint32_t nqw, GsMeshVert *out, uint32_t cap, uint32_t *prim) __attribute__((weak));
void gsge_mesh_draw(const GsMeshVert *v, uint32_t n, uint32_t prim) __attribute__((weak));
