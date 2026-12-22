/* gsge_movie.h - MEGAMIX-MOVIETEX: the movie's pictures go from the decoder thread straight into GPU textures */
#pragma once
#include <stdint.h>
typedef struct MoviePic {
    uint32_t *px;                           /* RGBA pixels, stride pixels a row (texture memory: write only) */
    uint32_t w, h, stride, gl;
    int filt;
    uint32_t out, mbh;                      /* the guest buffer it stands for (0: none), macroblocks a column */
} MoviePic;
/* the renderer (gs_ge.c, Vita), game's thread: (re)create p's texture for w x h; 0 = no */
int gsge_movie_alloc(MoviePic *p, uint32_t w, uint32_t h) __attribute__((weak));
const MoviePic *gsge_movie_shown(void) __attribute__((weak));   /* the picture the last upload named */
/* the pack (mmx_bga.c): the picture a guest address belongs to (NULL: none), off = bytes from its start */
const MoviePic *hle_pack_movie_at(uint32_t madr, uint32_t *off) __attribute__((weak));
