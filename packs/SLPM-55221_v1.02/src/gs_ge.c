/* gs_ge.c - SLPM-55221 pack: the PS2 GS drawing the game sends (GIF), redrawn with the PSP's GE. Marker GSGE.
 *
 * Fed by the core's graphics tap (PATCH-GIFTAP: hle_pack_gif_data = every quadword sent to the GIF by DMA or the
 * FIFO). What the game uses (captured with gifcap.bin, drawn on the PC with gs_render.py):
 *   - only SPRITE primitives, flat colour or textured; context 1 draws the frame (640 x 480, PSMCT24 at FBP 70),
 *     context 2 copies it to the display buffer (FBP 0) - that copy marks the end of a frame here;
 *   - textures PSMT8 with a PSMCT32 CLUT (CSM1), uploaded every frame as PSMCT32 images (the GS memory layouts make
 *     the 8-bit texture out of the 32-bit upload), MODULATE with TCC = 1, CLAMP;
 *   - alpha blending (Cs - Cd) * As + Cd and Cs * As + Cd; colour clamp; scissor per context.
 * Model: a 4 MB GS local memory with the real GS layouts (block / column tables). Uploads write it (a page counts as
 * changed only when a word really changes - the game re-sends identical textures every frame); a texture is turned
 * into a linear 8-bit texture for the GE only when a page under it changed. Sprites are scaled from 640 x 480 to
 * 362 x 272 (4:3, centred) and drawn as GE sprites in through mode; textures wider than 512 texels are split at 512.
 * PSP only (HLE_PSP): the host build gets nothing. ps2rc.cfg gsge = 0 switches it off (the text screen stays);
 * gsge_filter = 0 samples the textures sharp (nearest) instead of smoothed (linear, the default).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "hle.h"
#include "hle_cfg.h"

#if defined(HLE_PSP) || defined(HLE_VITA)
#ifdef HLE_VITA
/* GSGE-VITA (porta_vita.py): the same GS model (GS memory, uploads, content-cached slots, per-page write-back, T8 +
   CLUT) drawn with vitaGL on the Vita's GPU: 960x544, the 640x480 GS picture scaled to 725x544 (4:3), centred.
   Paletted textures (GL_COLOR_INDEX8_EXT, one GPU palette per CLUT) like the GE's T8 + CLUT; textures up to 1024 texels wide
   in one piece (the GE's 512 limit and the split at u = 512 are gone). */
#include <vitaGL.h>
#include <malloc.h>
#include "vita_menu.h"                /* VITA-MENU: screen mode, filter, the menu drawn before every swap */
#include <psp2/kernel/processmgr.h>
#include <psp2/io/fcntl.h>
#define sceKernelGetSystemTimeLow() ((uint32_t)sceKernelGetProcessTimeWide())
#define sceKernelDcacheWritebackRange(p, n) ((void)(p), (void)(n))
#define PSP_O_WRONLY SCE_O_WRONLY
#define PSP_O_CREAT SCE_O_CREAT
#define PSP_O_TRUNC SCE_O_TRUNC
#define GU_LINEAR GL_LINEAR
#define GU_NEAREST GL_NEAREST
#else
#include <psptypes.h>
#include <pspgu.h>
#include <pspdisplay.h>
#include <psputils.h>
#include <pspsysmem.h>
#include <pspthreadman.h>
#include <pspiofilemgr.h>
#endif

/* ------------------------------------------------------------------ GS memory layouts (GSdx tables) */
static const uint8_t bt32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
                                   {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
static const uint8_t ct32[8][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15},
                                   {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
                                   {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47},
                                   {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
static const uint8_t ct8[16][16] = {
    {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
    {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
    {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
    {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
    {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
    {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
    {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
    {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127},
    {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182},
    {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190},
    {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151},
    {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159},
    {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214},
    {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222},
    {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247},
    {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255}};

#define VRAM_WORDS (1u << 20)                                  /* 4 MB */
#define NPAGES 512u                                            /* 8 KB pages */
static uint32_t *vram;                                         /* the GS local memory */
static uint32_t pagegen[NPAGES], gen = 1;
#define NBLOCKS (VRAM_WORDS / 64u)                               /* 256-byte GS blocks */
static uint32_t blockgen[NBLOCKS];                             /* last change of each block */

static inline uint32_t a32(uint32_t x, uint32_t y, uint32_t bp, uint32_t bw)
{
    uint32_t blk = bp + (((y >> 5) * bw + (x >> 6)) << 5) + bt32[(y >> 3) & 3][(x >> 3) & 7];
    return ((blk << 6) + ct32[y & 7][x & 7]) & (VRAM_WORDS - 1);
}

/* ------------------------------------------------------------------ state */
static int on;                                                 /* 1 = the GE back-end runs */
static int filt = GU_LINEAR;                                   /* ps2rc.cfg gsge_filter = 0: nearest (sharp) */
static unsigned int __attribute__((aligned(64))) glist[256 * 1024 / 4];
static int list_open, list_id = 1;
static uint8_t *texpool;                                       /* converted textures (cached, written back) */
static uint32_t texpool_used;

typedef struct { uint64_t frame, xyoffset, scissor, alpha, tex0, clamp, test, zbuf; } GsCtx;   /* MEGAMIX-ZBUF: + zbuf */
static GsCtx gctx[2];
static uint64_t r_prim, r_rgbaq = 0x80808080ull, r_uv, r_st, r_bitbltbuf, r_trxpos, r_trxreg;
static float r_q = 1.0f;
static struct { int x, y; uint32_t u, v, rgba; float s, t, q; uint32_t z; } vq[3];   /* MEGAMIX-ZBUF: + z */
static uint32_t r_z;
static int nv;

/* host -> local transfer */
static struct { int on, psm; uint32_t bp, bw, x0, x, y, w, h, left; } xf;

/* GIF tag parser */
static struct { int on, flg, nreg, ri; uint32_t loops; uint8_t regs[16]; } tag;


/* emitted GE state (reset when a list starts) */
static int st_tex = -1, st_blend = -1, st_texon = -1, st_atest = -1, st_shade = -1;
static const void *st_texptr, *st_clut;
static int st_sc[4] = {-1, -1, -1, -1};

/* stats */
static uint64_t s_tris, s_tri_skipped, s_atest, s_sprites, s_frames, s_upload_px, s_upload_changed_px, s_conv, s_conv_px, s_flush, s_other_prim,
    s_unk_blend, s_skipped;
static uint64_t t_upload, t_conv, t_sync, t_mat, t_wpx, s_retire;
static uint64_t s_gl_uploads, s_draws;   /* GSGE-VITA */
static uint32_t t_gltex, n_gltex, t_gldraw, m_gldraw;   /* MEGAMIX-TEXCOPY: in this frame */
static unsigned last_blend_said;

/* screen mapping: 640 x 480 -> 362.7 x 272, centred (4:3) */
#ifdef HLE_VITA
#define SCR_W 960
#define SCR_H 544
#else
#define SCR_W 480
#define SCR_H 272
#endif
#define SC ((float)SCR_H / 480.0f)
#define OX (((float)SCR_W - 640.0f * SC) * 0.5f)
#ifdef HLE_VITA
/* VITA-MENU: the picture's placement (menu "Tela"): scale x / y and offset of the 640x480 GS picture */
static float g_scx = SC, g_scy = SC, g_ox = OX, g_oy = 0.0f;
static int g_menu_gen;
#endif

static inline uint32_t bits(uint64_t v, int lo, int n) { return (uint32_t)((v >> lo) & ((1ull << n) - 1)); }

/* ------------------------------------------------------------------ GE list */
static void list_begin(void)
{
#ifndef HLE_VITA
    sceGuStart(GU_DIRECT, glist);
#endif
    list_open = 1;
    list_id++;
    st_tex = st_blend = st_texon = st_atest = st_shade = -1;
    st_texptr = st_clut = NULL;
    st_sc[0] = st_sc[1] = st_sc[2] = st_sc[3] = -1;
}

static void list_end_sync(void)
{
    uint32_t t = sceKernelGetSystemTimeLow();
#ifndef HLE_VITA
    sceGuFinish();
    sceGuSync(0, 0);
#endif
    t_sync += sceKernelGetSystemTimeLow() - t;
    list_open = 0;
}

static void list_flush(void)                                   /* mid-frame: run what is queued, keep drawing */
{
    list_end_sync();
    s_flush++;
    list_begin();
}

/* GSGE-TRACE: a diagnostic of the uploads and the texture use over a window of frames (ps2rc.cfg gsge_trace =
   first frame, gsge_trace_n = frames; off by default). One line per upload ("gsge-up") and, at the end
   of each frame, one line per texture drawn ("gsge-tex": the texel box the sprites used). */
static uint32_t tr_first = 0, tr_n = 0;
static int tr_on;
static uint32_t tr_hash;
typedef struct { uint32_t tbp, tbw, cbp, n; float u0, u1, v0, v1; } TrTex;
static TrTex trtex[48];
static int ntrtex;

static void trace_tex(uint32_t tbp, uint32_t tbw, uint32_t cbp, float ua, float ub, float va, float vb)
{
    if (!tr_on) return;
    float u0 = ua < ub ? ua : ub, u1 = ua < ub ? ub : ua, v0 = va < vb ? va : vb, v1 = va < vb ? vb : va;
    for (int i = 0; i < ntrtex; i++)
        if (trtex[i].tbp == tbp && trtex[i].tbw == tbw && trtex[i].cbp == cbp) {
            TrTex *t = &trtex[i];
            if (u0 < t->u0) t->u0 = u0;
            if (u1 > t->u1) t->u1 = u1;
            if (v0 < t->v0) t->v0 = v0;
            if (v1 > t->v1) t->v1 = v1;
            t->n++;
            return;
        }
    if (ntrtex < 48) { TrTex t = {tbp, tbw, cbp, 1, u0, u1, v0, v1}; trtex[ntrtex++] = t; }
}

static void trace_frame_end(void)
{
    if (tr_on)
        for (int i = 0; i < ntrtex; i++)
            LOG("gsge-tex f %llu tbp %u tbw %u cbp %u sprites %u u %.0f-%.0f v %.0f-%.0f\n", (unsigned long long)s_frames,
                trtex[i].tbp, trtex[i].tbw, trtex[i].cbp, trtex[i].n, trtex[i].u0, trtex[i].u1, trtex[i].v0, trtex[i].v1);
    ntrtex = 0;
    tr_on = s_frames + 1 >= tr_first && s_frames + 1 < tr_first + tr_n;
}

/* GSGE-DUMP: the raw GIF data of frames gsge_dump .. gsge_dump + gsge_dump_n - 1 to gsge_dump.bin in the game
   folder (records like gifcap.bin: 1 = GIF data, 2 = frame marker with the GS display registers, 3 = end);
   off by default */
static uint32_t dump_first = 0, dump_n = 0;
static int dump_state;                                         /* 0 waiting, 1 writing, 2 done */
static SceUID dump_fd = -1;
static uint8_t *dump_buf;
static uint32_t dump_used;
static uint64_t dump_bytes;
#define DUMP_BUF (128u * 1024u)

static void dump_flush(void)
{
    if (dump_used && dump_fd >= 0) sceIoWrite(dump_fd, dump_buf, dump_used);
    dump_bytes += dump_used;
    dump_used = 0;
}

static void dump_put(const void *p, uint32_t n)
{
    const uint8_t *s8 = (const uint8_t *)p;
    while (n) {
        uint32_t k = DUMP_BUF - dump_used < n ? DUMP_BUF - dump_used : n;
        memcpy(dump_buf + dump_used, s8, k);
        dump_used += k; s8 += k; n -= k;
        if (dump_used == DUMP_BUF) dump_flush();
    }
}

static void dump_frame_marker(void)
{
    uint32_t h[4] = {2, 4, (uint32_t)s_frames, (uint32_t)((double)hle_vtime * 1000.0 / EE_HZ)};
    uint64_t r[8] = {hle_gs_priv_read(0x0000), hle_gs_priv_read(0x0020), hle_gs_priv_read(0x0070),
                     hle_gs_priv_read(0x0080), hle_gs_priv_read(0x0090), hle_gs_priv_read(0x00A0),
                     hle_gs_priv_read(0x00E0), (uint64_t)hle_gs_csr};
    dump_put(h, 16);
    dump_put(r, 64);
}

static void dump_at_frame(void)                                /* called when a frame is shown */
{
    if (!dump_n || dump_state == 2) return;
    if (dump_state == 0 && s_frames >= dump_first) {
        char path[320];
        snprintf(path, sizeof path, "%sgsge_dump.bin", hle_plat_disc_root());
        dump_buf = (uint8_t *)malloc(DUMP_BUF);
        dump_fd = dump_buf ? sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777) : -1;
        if (dump_fd < 0) { LOG("gsge: cannot create %s\n", path); dump_state = 2; return; }
        dump_state = 1;
        LOG("gsge: dumping the GIF data of frames %u-%u to %s\n", dump_first, dump_first + dump_n - 1, path);
    }
    if (dump_state == 1) {
        dump_frame_marker();
        if (s_frames >= dump_first + dump_n) {
            uint32_t h[4] = {3, 0, 1, (uint32_t)s_frames};
            dump_put(h, 16);
            dump_flush();
            sceIoClose(dump_fd);
            dump_fd = -1;
            dump_state = 2;
            LOG("gsge: dump closed: %llu bytes\n", (unsigned long long)dump_bytes);
        }
    }
}

static void dump_gif(const uint8_t *qw, uint32_t nqw, uint32_t madr)
{
    if (dump_state != 1) return;
    uint32_t h[4] = {1, nqw, madr, (uint32_t)s_frames};
    dump_put(h, 16);
    dump_put(qw, nqw * 16u);
}

static void stat_window(void);
#ifdef HLE_VITA
static void vb_flush(void);
static void menu_apply(void);
static void gl_slow(uint32_t t0, const char *what, uint32_t n);
static int st_depth = -1;                                      /* MEGAMIX-ZBUF: the depth state set (-1: unknown) */
#ifdef HLE_MEGAMIX                                             /* MEGAMIX-HEAVYPROF (mmx_heavy.c) */
extern int mmx_heavy_list;
extern volatile int mmx_in_gif;
void mmx_heavy_frame(uint32_t us, uint32_t sprites, uint32_t gif_us);
void mmx_heavy_sprite(uint32_t tme, uint32_t tbp, uint32_t psm, float x0, float y0, float x1, float y1, float u, float v, uint32_t col);
#endif
#endif
static void frame_present(void)
{
#ifdef HLE_VITA
    vb_flush();
#endif
    list_end_sync();
#ifdef HLE_VITA
    glDisable(GL_DEPTH_TEST);                                /* MEGAMIX-ZBUF: the menu draws with no depth test */
    st_depth = -1;
    vmenu_draw();                                            /* VITA-MENU: the menu / FPS over the picture */
    { uint32_t tg0 = sceKernelGetSystemTimeLow(); vglSwapBuffers(GL_FALSE); gl_slow(tg0, "swap", 0);
      /* MEGAMIX-HEAVYFRAME: what a slow frame was made of, for the log (at most one line every 10 frames) */
      static uint32_t last; static uint64_t p_spr, p_tri, p_dr, p_up, p_said; static unsigned said;
      static uint64_t p_conv, p_mat, p_wpx, p_px;              /* MEGAMIX-TEXCOPY */
      uint32_t now = sceKernelGetSystemTimeLow(), fr = now - last, up = (uint32_t)(t_upload - p_up), sw = now - tg0;
      if (s_frames > 300 && fr > 21000 && fr < 1000000 && s_frames >= p_said + 10 && said < 150) {
          said++; p_said = s_frames;
          LOG("gsge: slow frame %llu: %u.%u ms (GIF + drawing %u.%u, swap %u.%u); sprites %u, triangles %u, draw calls %u\n",
              (unsigned long long)s_frames, (unsigned)(fr / 1000), (unsigned)(fr / 100 % 10), (unsigned)(up / 1000), (unsigned)(up / 100 % 10),
              (unsigned)(sw / 1000), (unsigned)(sw / 100 % 10), (unsigned)(s_sprites - p_spr), (unsigned)(s_tris - p_tri), (unsigned)(s_draws - p_dr));
          LOG("gsge:   of it: %u KB from the game; conversions %.1f ms, textures to the GPU %.1f (%u binds), draw calls %.1f (the longest %.1f), "
              "GS memory %.1f + %.1f\n", (unsigned)((s_upload_px - p_px) >> 8), (double)(t_conv - p_conv) / 1e3, t_gltex / 1e3, (unsigned)n_gltex,
              t_gldraw / 1e3, m_gldraw / 1e3, (double)(t_wpx - p_wpx) / 1e3, (double)(t_mat - p_mat) / 1e3);
      }
      p_conv = t_conv; p_mat = t_mat; p_wpx = t_wpx; p_px = s_upload_px; t_gltex = n_gltex = t_gldraw = m_gldraw = 0;
#ifdef HLE_MEGAMIX
      if (s_frames > 300) mmx_heavy_frame(fr, (uint32_t)(s_sprites - p_spr), up);
#endif
      last = now; p_spr = s_sprites; p_tri = s_tris; p_dr = s_draws; p_up = t_upload; }
    if (g_menu_gen != vmenu_gen) menu_apply();
    if (s_frames < 3 || s_frames == 60 || s_frames == 600)
        LOG("gsge: frame %llu shown (%llu draw calls, %llu texture uploads, %llu sprites, %llu triangles so far)\n",
            (unsigned long long)s_frames, (unsigned long long)s_draws, (unsigned long long)s_gl_uploads,
            (unsigned long long)s_sprites, (unsigned long long)s_tris);
#else
    sceGuSwapBuffers();
#endif
    trace_frame_end();
    s_frames++;
    stat_window();                                           /* GSGE-STAT */
    dump_at_frame();
    list_begin();
#ifdef HLE_VITA
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);                                    /* MEGAMIX-ZBUF: the depth buffer starts at 0 too */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    st_sc[0] = st_sc[1] = st_sc[2] = st_sc[3] = -1;
#else
    sceGuClearColor(0xFF000000u);
    sceGuClear(GU_COLOR_BUFFER_BIT);
#endif
}

static uint64_t s_xfers, s_slot_hits, s_slot_new, s_materialize, s_hash_px;
#ifndef GSGE_STAT_N
#define GSGE_STAT_N 300
#endif
/* GSGE-STAT: every GSGE_STAT_N (300) shown frames, the window's cost per frame (where the renderer's time goes) */
static void stat_window(void)
{
    static uint64_t p[17];
    static uint32_t t_last;
    if (s_frames % GSGE_STAT_N) return;
    uint32_t now = sceKernelGetSystemTimeLow();
    uint64_t c[17] = {t_upload, t_conv, t_sync, s_upload_px, s_upload_changed_px, s_conv, s_conv_px, s_xfers,
                      s_slot_hits, s_slot_new, s_materialize, s_hash_px, s_sprites, s_tris, t_mat, t_wpx, s_retire};
    double n = (double)GSGE_STAT_N, real = t_last ? (double)(now - t_last) / 1000.0 / n : 0.0;
#define D(i) ((double)(c[i] - p[i]) / n)
    LOG("gsge-stat frames %llu: real %.1f ms/frame; GIF+uploads %.2f ms (texture conversions %.2f ms), GE wait %.2f ms; "
        "uploaded %.0f KB (changed %.0f KB), conversions %.1f (%.0f K texels), uploads %.1f (cached %.1f new %.1f "
        "write-backs %.1f, %.2f ms, slots retired %.1f), GS memory writes %.2f ms, hashed %.0f KB, sprites %.0f, "
        "triangles %.0f\n", (unsigned long long)s_frames, real,
        D(0) / 1000.0, D(1) / 1000.0, D(2) / 1000.0, D(3) * 4.0 / 1024.0, D(4) * 4.0 / 1024.0, D(5), D(6) / 1000.0,
        D(7), D(8), D(9), D(10), D(14) / 1000.0, D(16), D(15) / 1000.0, D(11) * 4.0 / 1024.0, D(12), D(13));
#undef D
    memcpy(p, c, sizeof p);
    t_last = now;
#ifdef HLE_VITA
    { static uint64_t d0; LOG("gsge-stat: %.1f draw calls per frame\n", (double)(s_draws - d0) / n); d0 = s_draws; }   /* MEGAMIX-FASTTRI */
#endif
}

/* ------------------------------------------------------------------ uploads and texture contents
 * The game streams its images through a few GS memory areas several times per frame (title screen: 7 images of
 * 320x256 PSMCT32 = 640x512 PSMT8 through 3 areas, identical every frame). So textures are cached by CONTENT:
 * an upload that fills whole pages from the area's corner ("slot candidate") is held back until it is complete,
 * hashed, and if that content was converted before, the GS memory is not written at all - the area becomes a
 * "slot" pointing at the converted texture (not materialized). Anything that reads such an area in another way
 * (a CLUT, another texture view, a partial upload) first writes the texture back into the GS memory
 * (materialize). Other uploads go straight to the GS memory, as before. */

#ifdef HLE_VITA
#define TEXPOOL (20u << 20)                                    /* MEGAMIX-TEXLRU: the images of several screens */
#else
#define TEXPOOL (6u << 20)
#endif
typedef struct { int used, imm; uint32_t tbp, tbw, w, h, gen, list, hash, dbw, uh; uint8_t *buf;
                 uint32_t gl, gl_gen, gl_w, gl_h, pal; int fmt; uint32_t lru, size; } Tex;   /* MEGAMIX-CT32: fmt 0 = T8, 1 = CT32 (RGBA) */   /* GSGE-VITA: the GL copy (gl_gen = uploaded gen) */
#ifdef HLE_VITA
#define NTEX 160
#else
#define NTEX 40
#endif
static Tex tex[NTEX];
typedef struct { int used, mat, partial; uint32_t dbp, dbw, h, pg0, pg1, hash; uint64_t valid, done; Tex *t; } Slot;
/* GSGE-V8: per page (bit i = page pg0 + i, slots of up to 64 pages; larger ones: every bit set = the whole slot)
   valid = the slot still holds the content of that page (not overwritten since), done = already written back */
#define NSLOT 64                                        /* GSGE-V7: menus use ~25 areas per frame (16 retired one each time) */
static Slot slots[NSLOT];

typedef struct { uint32_t cbp, gen, list, serial; uint32_t *p; int ring; } Clut;
#ifdef HLE_VITA
static uint32_t clut_store[8][256] __attribute__((aligned(16)));
static uint32_t clut_serial;
#endif
static Clut cluts[8];
static int clut_rr;

static struct { const uint8_t *p; uint32_t npx, madr; } pend[64];
static int hash_full;                                          /* ps2rc.cfg gsge_hash = 1: hash every word */
static int npend, defer, xf_touched;
static uint32_t wx, wy;                                        /* write cursor of the transfer */

static void trace_xfer_end(int how)
{
    if (tr_on)
        LOG("gsge-up f %llu dbp %u dbw %u psm %d at %u size %ux%u hash %08x %s\n", (unsigned long long)s_frames, xf.bp,
            xf.bw, xf.psm, xf.x0, xf.w, xf.h, tr_hash, how == 2 ? "cached" : how == 1 ? "written+slot" : "written");
}

static uint8_t *pool_take(uint32_t n);

static void mark_range(uint32_t pg0, uint32_t pg1)             /* the GS memory of these pages changed */
{
    gen++;
    for (uint32_t p = pg0; p < pg1 && p < NPAGES; p++) {
        pagegen[p] = gen;
        for (uint32_t b = p * 32u; b < p * 32u + 32u; b++) blockgen[b] = gen;
    }
}

/* GSGE-V8: page masks of a slot */
static uint64_t slot_mask(const Slot *s, uint32_t a, uint32_t b)   /* bits of pages [a, b) inside the slot */
{
    uint32_t n = s->pg1 - s->pg0;
    if (n > 64) return (a < s->pg1 && s->pg0 < b) ? ~0ull : 0;     /* big slot: all or nothing */
    if (a < s->pg0) a = s->pg0;
    if (b > s->pg1) b = s->pg1;
    if (a >= b) return 0;
    uint32_t i0 = a - s->pg0, i1 = b - s->pg0;
    uint64_t hi = i1 >= 64 ? ~0ull : ((1ull << i1) - 1);
    return hi & ~((1ull << i0) - 1);
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
/* MEGAMIX-NEONPX: a block: 4 columns of 16 words, each two rows, 2 pixels of one row then 2 of the next */
static inline uint32_t block_in(uint32_t *d, const uint32_t *s, uint32_t stride, int ct24)
{
    uint32x4_t diff = vdupq_n_u32(0), top = vdupq_n_u32(ct24 ? 0xFF000000u : 0);
    for (int r = 0; r < 4; r++, s += 2 * stride, d += 16) {
        const uint32_t *s1 = s + stride;
        __builtin_prefetch(s1 + stride); __builtin_prefetch(s1 + 2 * stride);
        for (int k = 0; k < 4; k++) {
            uint32x4_t n = vcombine_u32(vld1_u32(s + 2 * k), vld1_u32(s1 + 2 * k)), o = vld1q_u32(d + 4 * k);
            n = vbslq_u32(top, o, n);
            diff = vorrq_u32(diff, veorq_u32(n, o));
            vst1q_u32(d + 4 * k, n);
        }
    }
    uint32x2_t q = vorr_u32(vget_low_u32(diff), vget_high_u32(diff));
    return vget_lane_u32(vorr_u32(q, vrev64_u32(q)), 0);
}
static inline void block_out_rgba(uint32_t *d, const uint32_t *s, uint32_t stride)   /* alpha 0x80 = 1.0 -> 0xFF */
{
    const uint32x4_t am = vdupq_n_u32(0xFF000000u);
    for (int r = 0; r < 4; r++, d += 2 * stride, s += 16) {
        uint32_t *d1 = d + stride;
        for (int k = 0; k < 4; k++) {
            uint32x4_t p = vld1q_u32(s + 4 * k);
            uint8x16_t b = vreinterpretq_u8_u32(p);
            p = vbslq_u32(am, vreinterpretq_u32_u8(vqaddq_u8(b, b)), p);
            vst1_u32(d + 2 * k, vget_low_u32(p));
            vst1_u32(d1 + 2 * k, vget_high_u32(p));
        }
    }
}
/* MEGAMIX-TEXLRU: a column of a PSMT8 block (4 rows of 16) is 2 rows of 8 PSMCT32 pixels: rows 0 / 1 = bytes 0 and 2 of
   the pixels of each row, rows 2 / 3 = bytes 1 and 3; in the even columns rows 2 / 3 (in the odd ones rows 0 / 1) have
   the two halves of the 8 pixels swapped */
#define T8SW(v) vext_u8(v, v, 4)
static inline void t8_col(uint8_t *d, uint32_t w, uint8x8x4_t p, uint8x8x4_t q, int odd)
{
    if (odd) { p.val[0] = T8SW(p.val[0]); p.val[2] = T8SW(p.val[2]); q.val[0] = T8SW(q.val[0]); q.val[2] = T8SW(q.val[2]); }
    else { p.val[1] = T8SW(p.val[1]); p.val[3] = T8SW(p.val[3]); q.val[1] = T8SW(q.val[1]); q.val[3] = T8SW(q.val[3]); }
    vst1q_u8(d, vcombine_u8(p.val[0], p.val[2])); d += w;
    vst1q_u8(d, vcombine_u8(q.val[0], q.val[2])); d += w;
    vst1q_u8(d, vcombine_u8(p.val[1], p.val[3])); d += w;
    vst1q_u8(d, vcombine_u8(q.val[1], q.val[3]));
}
static inline void t8_block_linear(uint8_t *d, uint32_t w, const uint32_t *s, uint32_t stride)   /* from an upload's 8x8 pixels */
{
    for (int c = 0; c < 4; c++, d += 4 * w, s += 2 * stride) {
        __builtin_prefetch(s + 2 * stride); __builtin_prefetch(s + 3 * stride);
        t8_col(d, w, vld4_u8((const uint8_t *)s), vld4_u8((const uint8_t *)(s + stride)), c & 1);
    }
}
static inline uint8x8x4_t t8_planes(uint32x2_t a, uint32x2_t b, uint32x2_t c, uint32x2_t e)
{
    uint8x16x2_t u = vuzpq_u8(vreinterpretq_u8_u32(vcombine_u32(a, b)), vreinterpretq_u8_u32(vcombine_u32(c, e)));
    uint8x8x2_t x = vuzp_u8(vget_low_u8(u.val[0]), vget_high_u8(u.val[0])), y = vuzp_u8(vget_low_u8(u.val[1]), vget_high_u8(u.val[1]));
    uint8x8x4_t r = {{x.val[0], y.val[0], x.val[1], y.val[1]}};
    return r;
}
static inline void t8_block(uint8_t *d, uint32_t w, const uint32_t *s)       /* from the GS memory (block order) */
{
    __builtin_prefetch(s + 64); __builtin_prefetch(s + 72); __builtin_prefetch(s + 80); __builtin_prefetch(s + 88);
    for (int c = 0; c < 4; c++, d += 4 * w, s += 16) {
        uint32x4_t a = vld1q_u32(s), b = vld1q_u32(s + 4), e = vld1q_u32(s + 8), f = vld1q_u32(s + 12);
        t8_col(d, w, t8_planes(vget_low_u32(a), vget_low_u32(b), vget_low_u32(e), vget_low_u32(f)),
               t8_planes(vget_high_u32(a), vget_high_u32(b), vget_high_u32(e), vget_high_u32(f)), c & 1);
    }
}
static inline void t8_block_back(uint32_t *d, const uint8_t *s, uint32_t w)  /* the inverse: into the GS memory */
{
    for (int c = 0; c < 4; c++, s += 4 * w, d += 16) {
        uint8x16_t r0 = vld1q_u8(s), r1 = vld1q_u8(s + w), r2 = vld1q_u8(s + 2 * w), r3 = vld1q_u8(s + 3 * w);
        uint8x8x4_t p = {{vget_low_u8(r0), vget_low_u8(r2), vget_high_u8(r0), vget_high_u8(r2)}};
        uint8x8x4_t q = {{vget_low_u8(r1), vget_low_u8(r3), vget_high_u8(r1), vget_high_u8(r3)}};
        for (int k = (c & 1) ? 0 : 1; k < 4; k += 2) { p.val[k] = T8SW(p.val[k]); q.val[k] = T8SW(q.val[k]); }
        uint32_t lp[8], lq[8];
        vst4_u8((uint8_t *)lp, p); vst4_u8((uint8_t *)lq, q);
        for (int k = 0; k < 4; k++) {
            d[4 * k] = lp[2 * k]; d[4 * k + 1] = lp[2 * k + 1]; d[4 * k + 2] = lq[2 * k]; d[4 * k + 3] = lq[2 * k + 1];
        }
    }
}
#define NEON_BLOCKS 1
#endif
/* write the slot's texture back into the GS memory, only the pages in `want` that it still holds and that were not
   written back yet (GSGE-V8: a CLUT read of one page no longer writes the whole image back) */
static void slot_write_pages(Slot *s, uint64_t want)
{
    if (s->mat || !s->t) { s->mat = 1; return; }
    want &= s->valid & ~s->done;
    if (!want) return;
    uint32_t tm0 = sceKernelGetSystemTimeLow();                  /* GSGE-STAT */
    Tex *t = s->t;
    uint8_t *vb = (uint8_t *)vram;
    uint32_t tbw = s->dbw * 2u, w = tbw * 64u, h = s->h * 2u, n = s->pg1 - s->pg0;
    for (uint32_t by = 0; by < h; by += 16)
        for (uint32_t bx = 0; bx < w; bx += 16) {
            uint32_t blk = (s->dbp + ((((by >> 6) * (tbw >> 1)) + (bx >> 7)) << 5) + bt32[(by >> 4) & 3][(bx >> 4) & 7])
                           & (NBLOCKS - 1);
            if (n <= 64) {
                uint32_t pi = (blk >> 5) - s->pg0;
                if (pi >= 64 || !((want >> pi) & 1)) continue;
            }
            uint8_t *dst = vb + (blk << 8);
#ifdef NEON_BLOCKS
            t8_block_back((uint32_t *)dst, t->buf + by * w + bx, w);   /* MEGAMIX-TEXLRU */
            continue;
#endif
            for (uint32_t r = 0; r < 16; r++) {
                const uint8_t *src = t->buf + (by + r) * w + bx;
                const uint8_t *c = ct8[r];
                for (int x = 0; x < 16; x++) dst[c[x]] = src[x];
            }
        }
    s->done |= want;
    if (!(s->valid & ~s->done)) s->mat = 1;
    s_materialize++;
    if (n <= 64) {
        for (uint32_t i = 0; i < n; i++) if ((want >> i) & 1) mark_range(s->pg0 + i, s->pg0 + i + 1);
    } else mark_range(s->pg0, s->pg1);
    t_mat += sceKernelGetSystemTimeLow() - tm0;
}

static void slot_materialize(Slot *s) { slot_write_pages(s, ~0ull); }

static void slots_materialize(uint32_t pg0, uint32_t pg1)      /* before reading these pages */
{
    for (int i = 0; i < NSLOT; i++) {
        Slot *s = &slots[i];
        if (s->used && !s->mat && s->pg0 < pg1 && pg0 < s->pg1) slot_write_pages(s, slot_mask(s, pg0, pg1));
    }
}

/* before writing pages [pg0, pg1). keep_inside = 1: the write covers those pages whole (a slot-candidate upload):
   the slot just stops holding them; 0: a partial write - those pages are written back first (the rest of each page
   must be right). The pages outside stay with the slot, not written back until something reads them (GSGE-V8). */
static void slots_drop(uint32_t pg0, uint32_t pg1, int keep_inside)
{
    for (int i = 0; i < NSLOT; i++) {
        Slot *s = &slots[i];
        if (!s->used || s->pg1 <= pg0 || pg1 <= s->pg0) continue;
        uint64_t m = slot_mask(s, pg0, pg1);
        if (s->pg1 - s->pg0 > 64) {                             /* big slot (> 64 pages): written back whole */
            if (!s->mat && !(keep_inside && pg0 <= s->pg0 && s->pg1 <= pg1)) slot_materialize(s);
            s->used = 0;
            continue;
        }
        if (!s->mat && !keep_inside) slot_write_pages(s, m);    /* the partial write lands on the real content */
        s->valid &= ~m;
        s->partial = 1;                                        /* no longer the whole image */
        if (s->mat || !(s->valid & ~s->done)) s->used = 0;    /* nothing left that only the slot holds */
    }
}

static Slot *slot_new(void)
{
    for (int i = 0; i < NSLOT; i++) if (!slots[i].used) return &slots[i];
    slot_materialize(&slots[0]);                               /* full: retire the first one */
    s_retire++;
    return &slots[0];
}

static Tex *content_find(uint32_t hash, uint32_t dbw, uint32_t uh)
{
    for (int i = 0; i < NTEX; i++)
        if (tex[i].used && tex[i].imm && tex[i].hash == hash && tex[i].dbw == dbw && tex[i].uh == uh) return &tex[i];
    return NULL;
}

static void xfer_range(uint32_t *pg0, uint32_t *pg1)
{
    *pg0 = (xf.bp >> 5) + (xf.y >> 5) * xf.bw + (xf.x0 >> 6);
    *pg1 = (xf.bp >> 5) + ((xf.y + xf.h - 1) >> 5) * xf.bw + ((xf.x0 + xf.w - 1) >> 6) + 1;
}

static void xfer_start(void)
{
    xf.bp = bits(r_bitbltbuf, 32, 14);
    xf.bw = bits(r_bitbltbuf, 48, 6);
    xf.psm = (int)bits(r_bitbltbuf, 56, 6);
    xf.x0 = wx = bits(r_trxpos, 32, 11);
    xf.y = wy = bits(r_trxpos, 48, 11);
    xf.w = bits(r_trxreg, 0, 12);
    xf.h = bits(r_trxreg, 32, 12);
    xf.left = xf.w * xf.h;
    xf.on = xf.left && xf.w && xf.bw && (xf.psm == 0 || xf.psm == 1);
    if (!xf.on && xf.left) {
        static unsigned said;
        if (said++ < 8) LOG("gsge: upload format %d not handled (dbp %u, %ux%u)\n", xf.psm, xf.bp, xf.w, xf.h);
    }
    defer = xf.on && xf.psm == 0 && xf.x0 == 0 && xf.y == 0 && xf.w == xf.bw * 64u && !(xf.h & 31) && !(xf.bp & 31);
    npend = 0;
    xf_touched = 0;
    tr_hash = 2166136261u;
    s_xfers++;
}

static void write_px(const uint32_t *px, uint32_t npx)          /* into the GS memory, runs of 8 pixels */
{
    uint32_t tw0 = sceKernelGetSystemTimeLow();                  /* GSGE-STAT */
    static const uint8_t off[8] = {0, 1, 4, 5, 8, 9, 12, 13};
    uint32_t i = 0, changed = 0;
    const int ct24 = xf.psm == 1;
    const uint32_t xend = xf.x0 + xf.w;
    while (i < npx) {
        uint32_t x = wx, y = wy;
#ifdef NEON_BLOCKS
        if (x == xf.x0 && !((x | xf.w | y) & 7) && npx - i >= 8 * xf.w) {   /* MEGAMIX-NEONPX: 8 whole rows */
            for (uint32_t bx = 0; bx < xf.w; bx += 8) {
                uint32_t blk = (xf.bp + (((y >> 5) * xf.bw + ((x + bx) >> 6)) << 5) + bt32[(y >> 3) & 3][((x + bx) >> 3) & 7])
                               & (NBLOCKS - 1);
                if (block_in(vram + (blk << 6), px + i + bx, xf.w, ct24)) { blockgen[blk] = gen; pagegen[blk >> 5] = gen; changed += 64; }
            }
            i += 8 * xf.w;
            wy += 8;
            continue;
        }
#endif
        if (!(x & 7) && xend - x >= 8 && npx - i >= 8) {
            uint32_t blk = xf.bp + (((y >> 5) * xf.bw + (x >> 6)) << 5) + bt32[(y >> 3) & 3][(x >> 3) & 7];
            uint32_t base = ((blk << 6) + ct32[y & 7][0]) & (VRAM_WORDS - 1);
            uint32_t *d = vram + base;
            const uint32_t *s8 = px + i;
            uint32_t diff = 0;
            for (int k = 0; k < 8; k++) {
                uint32_t v = ct24 ? (d[off[k]] & 0xFF000000u) | (s8[k] & 0xFFFFFFu) : s8[k];
                diff |= d[off[k]] ^ v;
                d[off[k]] = v;
            }
            if (diff) { blockgen[base >> 6] = gen; pagegen[base >> 11] = gen; changed += 8; }
            i += 8;
            wx += 8;
        } else {
            uint32_t a = a32(x, y, xf.bp, xf.bw), v = px[i];
            if (ct24) v = (vram[a] & 0xFF000000u) | (v & 0xFFFFFFu);
            if (vram[a] != v) { vram[a] = v; blockgen[a >> 6] = gen; pagegen[a >> 11] = gen; changed++; }
            i++;
            wx++;
        }
        if (wx >= xend) { wx = xf.x0; wy++; }
    }
    s_upload_changed_px += changed;
    if (changed) gen++;
    t_wpx += sceKernelGetSystemTimeLow() - tw0;
}

static void write_immediate(const uint32_t *px, uint32_t npx)
{
    if (!xf_touched) {                                         /* the first write of this transfer */
        uint32_t pg0, pg1;
        xfer_range(&pg0, &pg1);
        slots_drop(pg0, pg1, 0);
        xf_touched = 1;
    }
    write_px(px, npx);
}

static void flush_pending(void)                                /* give up holding back: write what came */
{
    for (int i = 0; i < npend; i++) write_immediate((const uint32_t *)pend[i].p, pend[i].npx);
    npend = 0;
    defer = 0;
}

#ifdef HLE_VITA
static Tex *tex_slot(void);
static uint8_t *pool_take(uint32_t n);
static uint32_t lru_clock;
static uint64_t s_direct;
/* MEGAMIX-TEXLRU: a whole upload (PSMCT32, page aligned) straight into the 8-bit picture it will be read as: the same
   256-byte block is 8x8 pixels of one and 16x16 of the other, at the same place of the page. The GS memory gets it only
   if something else reads those pages (slot_write_pages). */
static Tex *direct_t8(uint32_t hash)
{
    static uint32_t *tmp;
    const uint32_t uw = xf.bw * 64u, w = uw * 2u, need = 8u * uw;
    uint32_t t0 = sceKernelGetSystemTimeLow();
    if (!tmp && !(tmp = (uint32_t *)memalign(64, 64u * 64u * 8u * 4u))) return NULL;
    Tex *t = tex_slot();
    t->used = 1; t->imm = 1; t->fmt = 0; t->tbp = xf.bp; t->tbw = xf.bw * 2u; t->w = w; t->h = xf.h * 2u;
    t->hash = hash; t->dbw = xf.bw; t->uh = xf.h; t->list = 0; t->lru = ++lru_clock;
    t->gen = 0x80000000u | (uint32_t)(t - tex);
    t->size = t->w * t->h;
    t->buf = pool_take(t->size);
    int c = 0;
    uint32_t off = 0;
    for (uint32_t y = 0; y < xf.h; y += 8) {
        const uint32_t *src;
        while (c < npend - 1 && off == pend[c].npx) { c++; off = 0; }
        if (pend[c].npx - off >= need) { src = (const uint32_t *)pend[c].p + off; off += need; }
        else {                                                 /* these rows come in more than one piece */
            for (uint32_t got = 0; got < need;) {
                if (off == pend[c].npx) { c++; off = 0; continue; }
                uint32_t n = pend[c].npx - off;
                if (n > need - got) n = need - got;
                memcpy(tmp + got, (const uint32_t *)pend[c].p + off, n * 4u);
                got += n; off += n;
            }
            src = tmp;
        }
        for (uint32_t x = 0; x < uw; x += 8) {
            uint8_t *d = t->buf + 2u * y * w + 2u * x;
#ifdef NEON_BLOCKS
            t8_block_linear(d, w, src + x, uw);
#else
            uint32_t b[64];
            for (uint32_t r = 0; r < 8; r++) for (uint32_t k = 0; k < 8; k++) b[ct32[r][k]] = src[r * uw + x + k];
            for (uint32_t r = 0; r < 16; r++) for (uint32_t k = 0; k < 16; k++) d[r * w + k] = ((const uint8_t *)b)[ct8[r][k]];
#endif
        }
    }
    s_conv_px += t->size;
    s_conv++; s_direct++;
    t_conv += sceKernelGetSystemTimeLow() - t0;
    return t;
}
#endif

static void finish_deferred(void)                              /* a whole slot-candidate upload is here */
{
    uint32_t h0 = 2166136261u, h1 = 0x9E3779B9u, h2 = 0x7F4A7C15u, h3 = 0x2545F491u;   /* 4 lanes: pipelines */
    for (int i = 0; i < npend; i++) {
        const uint32_t *px = (const uint32_t *)pend[i].p;
        uint32_t n = pend[i].npx, k = 0;
        h0 = (h0 ^ pend[i].madr) * 16777619u;                 /* where the game sends it from */
        if (hash_full || n <= 512) {
            for (; k + 4 <= n; k += 4) {
                h0 = (h0 ^ px[k]) * 16777619u;
                h1 = (h1 ^ px[k + 1]) * 16777619u;
                h2 = (h2 ^ px[k + 2]) * 16777619u;
                h3 = (h3 ^ px[k + 3]) * 16777619u;
            }
            for (; k < n; k++) h0 = (h0 ^ px[k]) * 16777619u;
            s_hash_px += n;
        } else {                                               /* the first and last 256 words + every 61st */
            for (k = 0; k < 256; k += 4) {
                h0 = (h0 ^ px[k]) * 16777619u; h1 = (h1 ^ px[k + 1]) * 16777619u;
                h2 = (h2 ^ px[k + 2]) * 16777619u; h3 = (h3 ^ px[k + 3]) * 16777619u;
            }
            for (k = n - 256; k < n; k++) h1 = (h1 ^ px[k]) * 16777619u;
            for (k = 256; k + 244 < n - 256; k += 244) {
                h2 = (h2 ^ px[k]) * 16777619u; h3 = (h3 ^ px[k + 61]) * 16777619u;
                h0 = (h0 ^ px[k + 122]) * 16777619u; h1 = (h1 ^ px[k + 183]) * 16777619u;
            }
            s_hash_px += 512u + (n - 512u) / 61u;
        }
        h0 = (h0 ^ n) * 16777619u;
    }
    uint32_t h = h0 ^ (h1 * 3u) ^ (h2 * 5u) ^ (h3 * 7u);
    tr_hash = h;
    uint32_t pg0 = xf.bp >> 5, pg1 = pg0 + xf.bw * (xf.h >> 5);
    Tex *t = content_find(h, xf.bw, xf.h);
    slots_drop(pg0, pg1, 1);
#ifdef HLE_VITA
    if (t) t->lru = ++lru_clock;
    int direct = !t && pg1 - pg0 > 2 && pg1 <= NPAGES;         /* one or two pages: palettes, small pieces */
    if (direct && !(t = direct_t8(h))) direct = 0;
#else
    const int direct = 0;
#endif
    Slot *s = slot_new();
    s->used = 1; s->dbp = xf.bp; s->dbw = xf.bw; s->h = xf.h; s->pg0 = pg0; s->pg1 = pg1; s->hash = h;
    s->partial = 0; s->done = 0; s->valid = (pg1 - pg0) >= 64 ? ~0ull : ((1ull << (pg1 - pg0)) - 1);   /* GSGE-V8 */
    if (t) {                                                   /* seen before: no GS memory write */
        s->mat = 0; s->t = t;
        mark_range(pg0, pg1);
        if (!direct) s_slot_hits++; else s_slot_new++;
        trace_xfer_end(direct ? 1 : 2);
    } else {
        xf_touched = 1;                                        /* the slots were dropped above */
        for (int i = 0; i < npend; i++) write_px((const uint32_t *)pend[i].p, pend[i].npx);
        s->mat = 1; s->t = NULL;
        s_slot_new++;
        trace_xfer_end(1);
    }
    npend = 0;
}

#ifdef HLE_VITA
#include "gsge_movie.h"                                        /* MEGAMIX-MOVIETEX */
static struct { const MoviePic *pic; uint32_t bp, bw; } mv;
const MoviePic *gsge_movie_shown(void) { return mv.pic; }
static int movie_run(uint32_t npx, uint32_t madr)              /* 1 = the transfer is a movie picture's column */
{
    if (!hle_pack_movie_at || xf.psm || xf.w != 16) return 0;
    uint32_t off;
    const MoviePic *p = hle_pack_movie_at(madr, &off);
    if (!p) return 0;
    if (off / (p->mbh * 1024u) * 16 != xf.x0) {
        static int said;
        if (said++ < 3) LOG("gsge: movie column %u uploaded at x %u\n", off / (p->mbh * 1024u), xf.x0);
    }
    mv.pic = p; mv.bp = xf.bp; mv.bw = xf.bw;
    xf.left -= npx;
    if (!xf.left) xf.on = 0;
    return 1;
}
#endif
static void image_run(const uint8_t *q, uint32_t nqw, uint32_t madr)   /* IMAGE quadwords of the active transfer */
{
    uint32_t npx = nqw * 4u;
    if (npx > xf.left) npx = xf.left;
    if (!npx) return;
#ifdef HLE_VITA
    if (movie_run(npx, madr)) return;
    if (mv.pic && xf.bp == mv.bp) mv.pic = NULL;               /* another image in its place */
#endif
    s_upload_px += npx;
    if (defer) {
        if (npend < 64) {
            pend[npend].p = q; pend[npend].npx = npx; pend[npend].madr = madr; npend++;
            xf.left -= npx;
            if (!xf.left) { finish_deferred(); xf.on = 0; }
            return;
        }
        flush_pending();
    }
    write_immediate((const uint32_t *)q, npx);
    xf.left -= npx;
    if (!xf.left) { xf.on = 0; trace_xfer_end(0); }
}

/* ------------------------------------------------------------------ textures */
#ifdef HLE_VITA
/* MEGAMIX-TEXLRU: the images stay until the room runs out, then the one unused for the longest time goes (before:
   everything went at once - the next frame converted and uploaded ~30 images again, 0.13-0.18 s at a screen change) */
static uint32_t texpool_size = TEXPOOL;
static uint64_t s_evict;
static void vb_flush(void);
static void tex_evict(Tex *t)
{
    if (st_texptr == (const void *)t) { vb_flush(); st_texptr = NULL; }
    for (int i = 0; i < NSLOT; i++)
        if (slots[i].t == t) {
            if (slots[i].used && !slots[i].mat) slot_materialize(&slots[i]);
            slots[i].mat = 1;
            slots[i].t = NULL;
        }
    if (t->gl) { GLuint id = t->gl; glDeleteTextures(1, &id); t->gl = 0; }
    t->used = 0; t->buf = NULL; t->size = 0; t->gl_gen = 0xFFFFFFFFu; t->pal = 0;
    texpool_used = 0;
    for (int i = 0; i < NTEX; i++) if (tex[i].used) texpool_used += (tex[i].size + 63u) & ~63u;
    gen++;                                                     /* the "same texture as before" shortcuts look again */
    s_evict++;
}
static Tex *tex_oldest(void)                                   /* never the newest: it is the one being filled */
{
    Tex *o = NULL;
    for (int i = 0; i < NTEX; i++) if (tex[i].used && tex[i].lru != lru_clock && (!o || (int32_t)(tex[i].lru - o->lru) < 0)) o = &tex[i];
    return o;
}
static uint8_t *pool_take(uint32_t n)
{
    n = (n + 63u) & ~63u;
    for (;;) {
        uint32_t off = 0;
        if (texpool_used + n <= texpool_size)
            for (int i = 0; i < NTEX && off + n <= texpool_size; i++) {
                if (!tex[i].used || !tex[i].buf) continue;
                uint32_t a = (uint32_t)(tex[i].buf - texpool), e = a + ((tex[i].size + 63u) & ~63u);
                if (a < off + n && off < e) { off = e; i = -1; }   /* taken: after it, look at all again */
            }
        else off = texpool_size;
        if (off + n <= texpool_size) { texpool_used += n; return texpool + off; }
        Tex *o = tex_oldest();
        if (!o) return texpool;                                /* not reachable: one image is at most 4 MB */
        tex_evict(o);
    }
}
static Tex *tex_slot(void)
{
    for (int i = 0; i < NTEX; i++) if (!tex[i].used) { tex[i].buf = NULL; tex[i].size = 0; return &tex[i]; }
    Tex *o = tex_oldest();
    if (!o) o = &tex[0];
    tex_evict(o);
    return o;
}
#else
static void pool_reset(void)
{
    if (list_open) list_flush();
    for (int i = 0; i < NSLOT; i++) if (slots[i].used && !slots[i].mat) slot_materialize(&slots[i]);
    for (int i = 0; i < NSLOT; i++) slots[i].t = NULL;
    for (int i = 0; i < NTEX; i++) { tex[i].used = 0; tex[i].gl_gen = 0xFFFFFFFFu; tex[i].pal = 0; }
    texpool_used = 0;
}

static uint8_t *pool_take(uint32_t n)
{
    n = (n + 63u) & ~63u;
    if (texpool_used + n > TEXPOOL) pool_reset();
    uint8_t *p = texpool + texpool_used;
    texpool_used += n;
    return p;
}

static Tex *tex_slot(void)
{
    for (int i = 0; i < NTEX; i++) if (!tex[i].used) return &tex[i];
    pool_reset();
    return &tex[0];
}
#endif

static uint32_t range_gen(uint32_t pg0, uint32_t pg1)
{
    uint32_t g = 0;
    for (uint32_t p = pg0; p < pg1 && p < NPAGES; p++) if (pagegen[p] > g) g = pagegen[p];
    return g;
}

static void convert_t8(uint8_t *out, uint32_t tbp, uint32_t tbw, uint32_t h, uint32_t since)
{
    uint32_t w = tbw * 64u;
    const uint8_t *vb = (const uint8_t *)vram;
    for (uint32_t by = 0; by < h; by += 16)
        for (uint32_t bx = 0; bx < w; bx += 16) {
            uint32_t blk = (tbp + ((((by >> 6) * (tbw >> 1)) + (bx >> 7)) << 5) + bt32[(by >> 4) & 3][(bx >> 4) & 7])
                           & (NBLOCKS - 1);
            if (since && blockgen[blk] <= since) continue;      /* this block did not change */
            const uint8_t *src = vb + (blk << 8);
            uint32_t rows = h - by < 16 ? h - by : 16;
            s_conv_px += rows * 16u;
#ifdef NEON_BLOCKS
            if (rows == 16) { t8_block(out + by * w + bx, w, (const uint32_t *)src); continue; }   /* MEGAMIX-TEXLRU */
#endif
            for (uint32_t r = 0; r < rows; r++) {
                uint8_t *d = out + (by + r) * w + bx;
                const uint8_t *c = ct8[r];
                for (int x = 0; x < 16; x++) d[x] = src[c[x]];
            }
        }
    sceKernelDcacheWritebackRange(out, w * h);
}

#ifdef HLE_VITA
#define TEX_USED(t, n) ((t)->lru = ++lru_clock, (t)->size = (n))
#define TEX_HIT(t) ((t)->lru = ++lru_clock)
#else
#define TEX_USED(t, n) ((void)0)
#define TEX_HIT(t) ((void)0)
#endif
/* a linear 8-bit texture (buffer width = tbw * 64) for PSMT8 at tbp, rows 0..h-1 */
static Tex *texture_t8(uint32_t tbp, uint32_t tbw, uint32_t h)
{
    uint32_t t0 = sceKernelGetSystemTimeLow();
    /* 1. an area holding a whole upload, viewed the way the game uploads its 8-bit images */
    for (int i = 0; i < NSLOT; i++) {
        Slot *s = &slots[i];
        if (!s->used || s->partial || s->dbp != tbp || s->dbw * 2u != tbw) continue;   /* GSGE-V8: whole ones only */
        if (!s->t) {                                           /* first time: convert it, keep it by content */
            Tex *t = tex_slot();
            uint32_t rows = s->h * 2u, alloc = rows > h ? rows : h;   /* the texture may claim more rows */
            t->used = 1; t->imm = 1; t->fmt = 0; t->tbp = tbp; t->tbw = tbw; t->w = tbw * 64u; t->h = rows;
            t->hash = s->hash; t->dbw = s->dbw; t->uh = s->h; t->list = 0;
            t->gen = 0x80000000u | (uint32_t)(t - tex);
            TEX_USED(t, t->w * alloc);
            t->buf = pool_take(t->w * alloc);
            convert_t8(t->buf, tbp, tbw, rows, 0);
            s->t = t;
            s_conv++;
            t_conv += sceKernelGetSystemTimeLow() - t0;
        }
        TEX_HIT(s->t);
        return s->t;
    }
    /* 2. by address: converted again when the GS memory under it changed */
    uint32_t pg0 = tbp >> 5, pg1 = pg0 + (tbw >> 1) * ((h + 63u) >> 6) + 1;
    slots_materialize(pg0, pg1);
    Tex *t = NULL;
    for (int i = 0; i < NTEX; i++)
        if (tex[i].used && !tex[i].imm && !tex[i].fmt && tex[i].tbp == tbp && tex[i].tbw == tbw && tex[i].h == h) { t = &tex[i]; break; }
    uint32_t g = range_gen(pg0, pg1);
    if (t) TEX_HIT(t);
    if (t && t->gen >= g) return t;                            /* unchanged */
    if (t && t->list == (uint32_t)list_id && list_open) list_flush();   /* the GE still has to read the old one */
    uint32_t since = 0;
    if (!t) {
        t = tex_slot();
        t->used = 1; t->imm = 0; t->fmt = 0; t->tbp = tbp; t->tbw = tbw; t->w = tbw * 64u; t->h = h; t->list = 0;
        TEX_USED(t, t->w * h);
        t->buf = pool_take(t->w * h);
    } else since = t->gen;
    convert_t8(t->buf, tbp, tbw, h, since);
    t->gen = g;
    s_conv++;
    t_conv += sceKernelGetSystemTimeLow() - t0;
    return t;
}

#ifdef HLE_VITA
/* MEGAMIX-CT32: a linear RGBA copy of a PSMCT32 texture (buffer width tbw * 64), rows 0..h-1 */
static void convert_ct32(uint32_t *out, uint32_t tbp, uint32_t tbw, uint32_t w, uint32_t h, uint32_t since)
{
    for (uint32_t by = 0; by < h; by += 8)
        for (uint32_t bx = 0; bx < w; bx += 8) {
            uint32_t blk = (tbp + (((by >> 5) * tbw + (bx >> 6)) << 5) + bt32[(by >> 3) & 3][(bx >> 3) & 7]) & (NBLOCKS - 1);
            if (since && blockgen[blk] <= since) continue;          /* this block did not change */
            const uint32_t *src = vram + (blk << 6);
            uint32_t rows = h - by < 8 ? h - by : 8;
            s_conv_px += rows * 8u;
#ifdef NEON_BLOCKS
            if (rows == 8) { block_out_rgba(out + by * w + bx, src, w); continue; }   /* MEGAMIX-NEONPX */
#endif
            for (uint32_t r = 0; r < rows; r++) {
                uint32_t *d = out + (by + r) * w + bx;
                const uint8_t *cc = ct32[r];
                for (int x = 0; x < 8; x++) {
                    uint32_t p = src[cc[x]], a = p >> 24;
                    d[x] = (p & 0xFFFFFFu) | ((a >= 0x80 ? 255u : a * 2u) << 24);
                }
            }
        }
}
static Tex *texture_ct32(uint32_t tbp, uint32_t tbw, uint32_t h)
{
    uint32_t t0 = sceKernelGetSystemTimeLow(), w = tbw * 64u;
    /* the pages it covers exactly (PSMCT32 pages: 64 x 32): a page more would also write back the content-cached
       areas next to it every frame (5 ms) */   /* MEGAMIX-CT32ROWS */
    uint32_t pg0 = tbp >> 5, pg1 = (tbp + tbw * ((h + 31u) >> 5) * 32u + 31u) >> 5;
    slots_materialize(pg0, pg1);
    Tex *t = NULL;
    for (int i = 0; i < NTEX; i++)
        if (tex[i].used && tex[i].fmt == 1 && tex[i].tbp == tbp && tex[i].tbw == tbw && tex[i].h == h) { t = &tex[i]; break; }
    uint32_t g = range_gen(pg0, pg1), since = 0;
    if (t) TEX_HIT(t);
    if (t && t->gen >= g) return t;                            /* unchanged */
    if (!t) {
        t = tex_slot();
        t->used = 1; t->imm = 0; t->fmt = 1; t->tbp = tbp; t->tbw = tbw; t->w = w; t->h = h; t->list = 0;
        t->gl_gen = 0xFFFFFFFFu;
        TEX_USED(t, w * h * 4u);
        t->buf = pool_take(w * h * 4u);
    } else since = t->gen;
    convert_ct32((uint32_t *)t->buf, tbp, tbw, w, h, since);
    t->gen = g;
    s_conv++;
    t_conv += sceKernelGetSystemTimeLow() - t0;
    return t;
}
#endif

static const uint32_t *clut_ct32(uint32_t cbp, int csm1)
{
    uint32_t pg = cbp >> 5;
    slots_materialize(pg, pg + 1);
    uint32_t g = range_gen(pg, pg + 1);
    for (int i = 0; i < 8; i++)
        if (cluts[i].p && cluts[i].cbp == cbp && cluts[i].list == (uint32_t)list_id && cluts[i].gen >= g)
            return cluts[i].p;
#ifdef HLE_VITA
    int slot = clut_rr++ & 7;
    uint32_t *p = clut_store[slot];
#else
    uint32_t *p = (uint32_t *)(((uintptr_t)sceGuGetMemory(1024 + 16) + 15u) & ~(uintptr_t)15u);
#endif
    for (int i = 0; i < 256; i++) {
        int pos = csm1 ? ((i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1)) : i;
        uint32_t c = vram[a32((uint32_t)pos & 15u, (uint32_t)pos >> 4, cbp, 1)];
        uint32_t a = c >> 24;
        a = a >= 0x80 ? 255 : a * 2;
        p[i] = (c & 0xFFFFFFu) | (a << 24);
    }
#ifdef HLE_VITA
    Clut *e = &cluts[slot];
    e->serial = ++clut_serial;
    e->ring = -1;
#else
    Clut *e = &cluts[clut_rr++ & 7];
#endif
    e->cbp = cbp; e->gen = g; e->list = (uint32_t)list_id; e->p = p;
    return p;
}

/* ------------------------------------------------------------------ drawing */
#ifdef HLE_VITA
/* GSGE-VITA: triangles of the same state are collected and drawn with one glDrawArrays (vb_flush before any state
   change, before a texture is uploaded again and at the end of the frame) */
typedef struct { float x, y, z, u, v; uint32_t color; } VglVert;   /* MEGAMIX-ZBUF: + z */
#define VB_MAX 6144
static VglVert vb[VB_MAX];
static int vb_n, vb_tex;                                       /* vb_tex: the batch is textured */
static int blend_fix = -1;                                     /* 0..255: the blend's FIX goes in the vertex alpha */
static int use_pal = 1;                                        /* cfg gsge_pal = 0: T8 + CLUT expanded on the CPU */
/* GSGE-VITA palettes: vitaGL keeps ONE global palette (glColorTable frees the previous one even while textures use
   it), so each CLUT gets its own GPU copy from a ring and the texture's GXM descriptor points at it
   (sceGxmTextureSetPalette). GXM copies the descriptor at every draw, so re-pointing a texture later does not change
   the draws already queued; a ring entry is reused only after PAL_RING newer CLUTs (many frames). */
#define PAL_RING 1024
static uint32_t *pal_ring;
static uint32_t pal_next;
static uint32_t *rgba_tmp;                                     /* gsge_pal = 0: the expanded texture */
static unsigned gl_err_said;
static void gl_check(const char *where)                        /* the first GL errors, for the log */
{
    GLenum e = glGetError();
    if (e != GL_NO_ERROR && gl_err_said < 24) { gl_err_said++; LOG("gsge: GL error %04x after %s\n", (unsigned)e, where); }
}
/* MEGAMIX-TEXLRU: one graphics call that took long (a program read from the card, memory...), for the log */
static void gl_slow(uint32_t t0, const char *what, uint32_t n)
{
    uint32_t us = sceKernelGetSystemTimeLow() - t0;
    static unsigned said;
    if (*what == 't') { t_gltex += us; n_gltex++; }            /* MEGAMIX-TEXCOPY: for the "slow frame" line */
    else if (*what == 'g') { t_gldraw += us; if (us > m_gldraw) m_gldraw = us; }
    if (us < 15000 || said >= 60) return;
    said++;
    LOG("gsge: slow: frame %llu: %s took %u.%u ms (%u; texture %d, alpha test %x, blend %x, %u KB of images)\n",
        (unsigned long long)s_frames, what, (unsigned)(us / 1000), (unsigned)(us / 100 % 10), (unsigned)n, st_texon,
        (unsigned)st_atest, (unsigned)st_blend, (unsigned)(texpool_used >> 10));
}
static void vb_flush(void)
{
    if (!vb_n) return;
    uint32_t tg0 = sceKernelGetSystemTimeLow();
    glVertexPointer(3, GL_FLOAT, sizeof(VglVert), &vb[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(VglVert), &vb[0].u);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(VglVert), &vb[0].color);
    glDrawArrays(GL_TRIANGLES, 0, vb_n);
    gl_slow(tg0, "glDrawArrays", (uint32_t)vb_n);
    if (s_draws < 64) gl_check("glDrawArrays");
    vb_n = 0;
    s_draws++;
}
/* MEGAMIX-ZBUF: g_z = the depth of the vertices vb_put writes; set_depth (before a primitive) the test / write mode */
static float g_z = 1.0f, z_scale = 1.0f / 65536.0f;
static uint32_t z_max = 0xFFFFu;
static int zbuf_off = -1;
static float z_off;                                            /* MEGAMIX-ZFLAT */
static inline float zdepth(uint32_t z)                          /* GS Z -> the vertex z (glOrtho near -1 far 1: depth = Z / range) */
{
    if (z > z_max) z = z_max;
    return 0.9995f * (1.0f - 2.0f * ((float)z * z_scale)) - z_off;   /* a hair inside the near / far planes (no clipping) */
}
static inline void vb_put(float x, float y, float u, float v, uint32_t col)
{
    if (vb_n >= VB_MAX) vb_flush();
    VglVert *p = &vb[vb_n++];
    p->x = x; p->y = y; p->z = g_z; p->u = u; p->v = v; p->color = col;
}
static int z_flat;                                             /* MEGAMIX-ZFLAT: 1 = a sprite at Z 0, 2 = at the largest Z */
static void set_depth(const GsCtx *c)
{
    if (zbuf_off < 0) { const char *e = hle_cfg_get("gsge_zbuf"); zbuf_off = e && *e == '0'; }
    uint32_t zte = bits(c->test, 16, 1), ztst = bits(c->test, 17, 2), zmsk = bits(c->zbuf, 32, 1), zpsm = bits(c->zbuf, 24, 4);
    int key = (zte && !zbuf_off) ? (int)(1u | ztst << 1 | zmsk << 3 | zpsm << 4) : 0;
    if (key && ztst == 2) key |= z_flat << 8;
    if (key == st_depth) return;
    vb_flush();
    st_depth = key;
    z_max = zpsm == 0 ? 0xFFFFFFFFu : zpsm == 1 ? 0xFFFFFFu : 0xFFFFu;
    z_scale = zpsm == 0 ? 1.0f / 4294967296.0f : zpsm == 1 ? 1.0f / 16777216.0f : 1.0f / 65536.0f;
    if (!key) { glDisable(GL_DEPTH_TEST); return; }
    static const GLenum fn[4] = {GL_NEVER, GL_ALWAYS, GL_GEQUAL, GL_GREATER};
    glEnable(GL_DEPTH_TEST);
    z_off = key >> 8 == 1 ? 2e-5f : 0.0f;
    glDepthFunc(key >> 8 == 2 ? GL_ALWAYS : fn[ztst]);
    glDepthMask(zmsk || key >> 8 == 1 ? GL_FALSE : GL_TRUE);
}
static int flat_class(const GsCtx *c, uint32_t z)
{
    uint32_t zpsm = bits(c->zbuf, 24, 4), zm = zpsm == 0 ? 0xFFFFFFFFu : zpsm == 1 ? 0xFFFFFFu : 0xFFFFu;
    return z == 0 ? 1 : z >= zm ? 2 : 0;
}
static void sprite_depth(const GsCtx *c, uint32_t z)
{
    z_flat = flat_class(c, z);
    set_depth(c);
    g_z = zdepth(z);
    z_flat = 0;
}
static inline uint32_t fix_alpha(uint32_t col) { return blend_fix >= 0 ? (col & 0xFFFFFFu) | ((uint32_t)blend_fix << 24) : col; }

static void set_scissor(const GsCtx *c)
{
    float x0 = g_ox + bits(c->scissor, 0, 11) * g_scx, x1 = g_ox + (bits(c->scissor, 16, 11) + 1) * g_scx;
    float y0 = g_oy + bits(c->scissor, 32, 11) * g_scy, y1 = g_oy + (bits(c->scissor, 48, 11) + 1) * g_scy;
    int sc[4] = {(int)x0, (int)y0, (int)(x1 + 0.999f), (int)(y1 + 0.999f)};   /* [x0, x1) x [y0, y1) */
    if (sc[0] < 0) sc[0] = 0;
    if (sc[1] < 0) sc[1] = 0;
    if (sc[2] > SCR_W) sc[2] = SCR_W;
    if (sc[3] > SCR_H) sc[3] = SCR_H;
    if (memcmp(sc, st_sc, sizeof sc)) {
        vb_flush();
        if (st_sc[0] < 0) glEnable(GL_SCISSOR_TEST);
        glScissor(sc[0], SCR_H - sc[3], sc[2] - sc[0] > 0 ? sc[2] - sc[0] : 0, sc[3] - sc[1] > 0 ? sc[3] - sc[1] : 0);
        memcpy(st_sc, sc, sizeof sc);
    }
}

static int set_blend(int abe, uint64_t alpha)
{
    int key = abe ? (int)(alpha & 0xFF) | (int)(bits(alpha, 32, 8) << 8) : -2;
    if (key == st_blend) return 1;
    vb_flush();
    st_blend = key;
    blend_fix = -1;
    if (!abe) { glDisable(GL_BLEND); return 1; }
    int a = bits(alpha, 0, 2), b = bits(alpha, 2, 2), c = bits(alpha, 4, 2), d = bits(alpha, 6, 2);
    uint32_t fix = bits(alpha, 32, 8), f = fix >= 0x80 ? 255 : fix * 2;
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    if (a == 0 && b == 1 && c == 0 && d == 1)       glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);   /* (Cs-Cd)*As+Cd */
    else if (a == 0 && b == 2 && c == 0 && d == 1)  glBlendFunc(GL_SRC_ALPHA, GL_ONE);                   /* Cs*As+Cd */
    else if (a == 0 && b == 1 && c == 2 && d == 1)  { glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); blend_fix = (int)f; }
    else if (a == 0 && b == 2 && c == 2 && d == 1)  { glBlendFunc(GL_SRC_ALPHA, GL_ONE); blend_fix = (int)f; }
    else if (a == 2 && b == 0 && c == 0 && d == 1)  { glBlendEquation(GL_FUNC_REVERSE_SUBTRACT); glBlendFunc(GL_SRC_ALPHA, GL_ONE); }   /* Cd - Cs*As */
    else if (a == 2 && b == 2 && d == 0)            glBlendFunc(GL_ONE, GL_ZERO);                        /* Cs */
    else {
        s_unk_blend++;
        if (last_blend_said != (alpha & 0xFF) && s_unk_blend < 32) {
            last_blend_said = (unsigned)(alpha & 0xFF);
            LOG("gsge: blend ALPHA %02x (fix %02x) not mapped - drawn as (Cs-Cd)*As+Cd\n", (unsigned)(alpha & 0xFF), fix);
        }
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    return 1;
}

static void set_atest(uint64_t test)
{
    int ate = (int)bits(test, 0, 1), atst = (int)bits(test, 1, 3), afail = (int)bits(test, 12, 2);
    uint32_t aref = bits(test, 4, 8);
    int key = (ate && (afail == 0 || afail == 2)) ? (atst | (int)(aref << 4)) : -2;
    if (key == st_atest) return;
    vb_flush();
    st_atest = key;
    if (key == -2) { glDisable(GL_ALPHA_TEST); return; }
    static const GLenum fn[8] = {GL_NEVER, GL_ALWAYS, GL_LESS, GL_LEQUAL, GL_EQUAL, GL_GEQUAL, GL_GREATER, GL_NOTEQUAL};
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(fn[atst], (aref >= 0x80 ? 255.0f : (float)(aref * 2)) / 255.0f);
    s_atest++;
}

static inline uint32_t col2x(uint32_t c)                       /* PS2 0x80 = 1.0 -> 0xFF = 1.0 */
{
    uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF, a = c >> 24;
    r = r >= 0x80 ? 255 : r * 2; g = g >= 0x80 ? 255 : g * 2; b = b >= 0x80 ? 255 : b * 2; a = a >= 0x80 ? 255 : a * 2;
    return r | (g << 8) | (b << 16) | (a << 24);
}

static void tex_off(void)
{
    if (st_texon != 0) { vb_flush(); glDisable(GL_TEXTURE_2D); st_texon = 0; }
}

/* MEGAMIX-TEXCOPY: vitaGL has no plain copy for GL_RED -> GL_COLOR_INDEX8_EXT: it goes pixel by pixel through two
   function pointers (5 ms for a 640x512 picture, and a new screen brings 5 or 6 of them in one frame). So the texture is
   made empty and the picture copied into its memory (the same layout: w is a multiple of 64). cfg gsge_texcopy=0: off */
static int texcopy = -1;
static int tex_copy_p8(const Tex *t)
{
    if (texcopy < 0) { const char *v = hle_cfg_get("gsge_texcopy"); texcopy = !(v && *v == '0'); }
    if (!texcopy || (t->w & 7)) return 0;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, (GLsizei)t->w, (GLsizei)t->h, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
    SceGxmTexture *gt = vglGetGxmTexture(GL_TEXTURE_2D);
    void *p = gt && sceGxmTextureGetWidth(gt) == t->w ? sceGxmTextureGetData(gt) : NULL;
    if (!p) { texcopy = 0; LOG("gsge: no direct access to a texture's memory\n"); return 0; }
    memcpy(p, t->buf, t->w * t->h);
    return 1;
}
/* the GL copy of a converted T8 texture (uploaded again when its content changed) + its palette */
static void bind_texture(Tex *t, const uint32_t *clut)
{
    uint32_t pal = 0;
    if (clut) pal = cluts[(clut - clut_store[0]) / 256].serial;
    int need_upload = !t->gl || t->gl_gen != t->gen || t->gl_w != t->w || t->gl_h != t->h;
    int need_pal = t->pal != pal || need_upload;
    if (!use_pal && need_pal) need_upload = 1;                 /* the expanded copy depends on the palette */
    if (st_texon == 1 && st_texptr == t && !need_upload && !need_pal) return;
    vb_flush();
    uint32_t tg0 = sceKernelGetSystemTimeLow();
    if (st_texon != 1) { glEnable(GL_TEXTURE_2D); st_texon = 1; }
    if (!t->gl) { GLuint id; glGenTextures(1, &id); t->gl = id; }
    glBindTexture(GL_TEXTURE_2D, t->gl);
    if (need_upload && !use_pal) {
        uint32_t n = t->w * t->h;
        if (!rgba_tmp) rgba_tmp = (uint32_t *)memalign(64, 1024u * 1024u * 4u);
        if (clut && rgba_tmp && n <= 1024u * 1024u) for (uint32_t i = 0; i < n; i++) rgba_tmp[i] = clut[t->buf[i]];
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)t->w, (GLsizei)t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba_tmp);
    } else if (need_upload && !tex_copy_p8(t)) {               /* MEGAMIX-TEXCOPY */
        /* vitaGL reads 8-bit input as GL_RED (GL_COLOR_INDEX is refused: GL_INVALID_VALUE, no texture) */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, (GLsizei)t->w, (GLsizei)t->h, 0, GL_RED,
                     GL_UNSIGNED_BYTE, t->buf);
    }
    if (need_upload) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        t->gl_gen = t->gen; t->gl_w = t->w; t->gl_h = t->h;
        if (s_gl_uploads < 64) gl_check("glTexImage2D");
        if (s_gl_uploads < 3)
            LOG("gsge: texture upload %llu: %ux%u %s\n", (unsigned long long)s_gl_uploads, t->w, t->h,
                use_pal ? "P8 + GPU palette" : "RGBA (CPU palette)");
        s_gl_uploads++;
    }
    if (need_pal && clut && use_pal && pal_ring) {
        Clut *e = &cluts[(clut - clut_store[0]) / 256];
        if (e->ring < 0) {                                     /* this CLUT's GPU copy */
            e->ring = (int)(pal_next++ % PAL_RING);
            memcpy(pal_ring + (uint32_t)e->ring * 256u, clut, 1024);
        }
        SceGxmTexture *gt = vglGetGxmTexture(GL_TEXTURE_2D);
        if (gt) sceGxmTextureSetPalette(gt, pal_ring + (uint32_t)e->ring * 256u);
    }
    if (need_pal) t->pal = pal;
    st_texptr = t;
    t->list = (uint32_t)list_id;
    gl_slow(tg0, "texture upload", t->w * t->h);
}

/* MEGAMIX-CT32: the GL copy of an RGBA (PSMCT32) texture, uploaded again when its content changed */
static void bind_rgba(Tex *t)
{
    int need = !t->gl || t->gl_gen != t->gen || t->gl_w != t->w || t->gl_h != t->h;
    if (st_texon == 1 && st_texptr == t && !need) return;
    vb_flush();
    uint32_t tg0 = sceKernelGetSystemTimeLow();
    if (st_texon != 1) { glEnable(GL_TEXTURE_2D); st_texon = 1; }
    if (!t->gl) { GLuint id; glGenTextures(1, &id); t->gl = id; }
    glBindTexture(GL_TEXTURE_2D, t->gl);
    if (need) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)t->w, (GLsizei)t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->buf);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        t->gl_gen = t->gen; t->gl_w = t->w; t->gl_h = t->h;
        static int said;
        if (said++ < 2) LOG("gsge: 32-bit texture upload %ux%u (movie picture)\n", t->w, t->h);
        s_gl_uploads++;
    }
    st_texptr = t;
    t->list = (uint32_t)list_id;
    gl_slow(tg0, "texture upload", t->w * t->h);
}

static void qs_forget(void);
/* MEGAMIX-MOVIETEX: a texture whose memory the decoder thread writes (linear RGBA) */
int gsge_movie_alloc(MoviePic *p, uint32_t w, uint32_t h)
{
    if (!on) return 0;
    uint32_t st = (w + 63u) & ~63u, rows = (h + 15u) & ~15u;
    vb_flush();
    uint32_t tg0 = sceKernelGetSystemTimeLow();
    qs_forget();                                               /* MEGAMIX-QUICKSPRITE: another texture is bound */
    if (p->gl) { GLuint id = p->gl; glDeleteTextures(1, &id); p->gl = 0; }
    p->px = NULL;
    uint32_t *z = (uint32_t *)calloc(st * rows, 4);
    if (!z) return 0;
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)st, (GLsizei)rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, z);
    free(z);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    st_texptr = NULL;                                          /* another texture is bound now */
    gl_slow(tg0, "movie texture", st * rows);
    SceGxmTexture *gt = vglGetGxmTexture(GL_TEXTURE_2D);
    p->gl = id;
    p->filt = -1;
    if (!gt || sceGxmTextureGetWidth(gt) != st || !(p->px = (uint32_t *)sceGxmTextureGetData(gt))) {
        LOG("gsge: no direct access to a movie texture\n");
        p->px = NULL;
        return 0;
    }
    p->w = w; p->h = h; p->stride = st;
    static int said;
    if (said++ < 12) LOG("gsge: movie texture %ux%u (stride %u)\n", w, h, st);
    return 1;
}
static void bind_movie(MoviePic *p)
{
    if (st_texon == 1 && st_texptr == (const void *)p && p->filt == filt) return;
    vb_flush();
    if (st_texon != 1) { glEnable(GL_TEXTURE_2D); st_texon = 1; }
    glBindTexture(GL_TEXTURE_2D, p->gl);
    if (p->filt != filt) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
        p->filt = filt;
    }
    st_texptr = (const void *)p;
}

/* a sprite = 2 triangles; u, v in texels of the bound texture (t), or untextured (t = NULL) */
static void vgl_sprite(const Tex *t, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                       uint32_t col)
{
    float iw = t ? 1.0f / (float)t->w : 0.0f, ih = t ? 1.0f / (float)t->h : 0.0f;
    float X0 = g_ox + x0 * g_scx, X1 = g_ox + x1 * g_scx, Y0 = g_oy + y0 * g_scy, Y1 = g_oy + y1 * g_scy;
    u0 *= iw; u1 *= iw; v0 *= ih; v1 *= ih;
    col = fix_alpha(col);
    vb_put(X0, Y0, u0, v0, col); vb_put(X1, Y0, u1, v0, col); vb_put(X0, Y1, u0, v1, col);
    vb_put(X1, Y0, u1, v0, col); vb_put(X1, Y1, u1, v1, col); vb_put(X0, Y1, u0, v1, col);
}
/* VITA-MENU: the menu's choices -> the picture's placement and the texture filter */
static void menu_apply(void)
{
    g_menu_gen = vmenu_gen;
    switch (vmenu.screen) {
    case 1:  g_scx = (float)SCR_W / 640.0f; g_scy = (float)SCR_H / 480.0f; g_ox = 0.0f; g_oy = 0.0f; break;   /* stretched */
    case 2:  g_scx = g_scy = (float)SCR_W / 640.0f; g_ox = 0.0f; g_oy = ((float)SCR_H - 480.0f * g_scy) * 0.5f; break;   /* zoom */
    default: g_scx = g_scy = SC; g_ox = OX; g_oy = 0.0f; break;                                               /* 4:3 */
    }
    int f = vmenu.filter ? GL_LINEAR : GL_NEAREST;
    if (f != filt) {
        filt = f;
        for (int i = 0; i < NTEX; i++) tex[i].gl_gen = 0xFFFFFFFFu;   /* uploaded again with the new filter */
    }
    st_sc[0] = st_sc[1] = st_sc[2] = st_sc[3] = -1;
}
#else
typedef struct { float u, v; uint32_t color; float x, y, z; } GeVert;

static void set_scissor(const GsCtx *c)
{
    float x0 = OX + bits(c->scissor, 0, 11) * SC, x1 = OX + (bits(c->scissor, 16, 11) + 1) * SC;
    float y0 = bits(c->scissor, 32, 11) * SC, y1 = (bits(c->scissor, 48, 11) + 1) * SC;
    int sc[4] = {(int)x0, (int)y0, (int)(x1 + 0.999f) - 1, (int)(y1 + 0.999f) - 1};
    if (sc[0] < 0) sc[0] = 0;
    if (sc[1] < 0) sc[1] = 0;
    if (sc[2] > 479) sc[2] = 479;
    if (sc[3] > 271) sc[3] = 271;
    if (memcmp(sc, st_sc, sizeof sc)) {
        sceGuSendCommandi(212, (sc[1] << 10) | sc[0]);            /* SCISSOR1: top-left */
        sceGuSendCommandi(213, (sc[3] << 10) | sc[2]);            /* SCISSOR2: bottom-right, inclusive */
        memcpy(st_sc, sc, sizeof sc);
    }
}

static int set_blend(int abe, uint64_t alpha)
{
    int key = abe ? (int)(alpha & 0xFF) | (int)(bits(alpha, 32, 8) << 8) : -2;
    if (key == st_blend) return 1;
    if (!abe) { sceGuDisable(GU_BLEND); st_blend = key; return 1; }
    int a = bits(alpha, 0, 2), b = bits(alpha, 2, 2), c = bits(alpha, 4, 2), d = bits(alpha, 6, 2);
    uint32_t fix = bits(alpha, 32, 8), f = fix >= 0x80 ? 255 : fix * 2;
    uint32_t ffix = f | (f << 8) | (f << 16);
    sceGuEnable(GU_BLEND);
    if (a == 0 && b == 1 && c == 0 && d == 1)       sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    else if (a == 0 && b == 2 && c == 0 && d == 1)  sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFF);
    else if (a == 0 && b == 1 && c == 2 && d == 1)  sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, ffix, 0xFFFFFF - ffix);
    else if (a == 0 && b == 2 && c == 2 && d == 1)  sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, ffix, 0xFFFFFF);
    else if (a == 2 && b == 0 && c == 0 && d == 1)  sceGuBlendFunc(GU_REVERSE_SUBTRACT, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFF);   /* Cd - Cs*As */
    else if (a == 2 && b == 2 && d == 0)            sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0xFFFFFF, 0);   /* Cs */
    else {
        s_unk_blend++;
        if (last_blend_said != (alpha & 0xFF) && s_unk_blend < 32) {
            last_blend_said = (unsigned)(alpha & 0xFF);
            LOG("gsge: blend ALPHA %02x (fix %02x) not mapped - drawn as (Cs-Cd)*As+Cd\n", (unsigned)(alpha & 0xFF), fix);
        }
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    }
    st_blend = key;
    return 1;
}

static void set_atest(uint64_t test)
{
    int ate = (int)bits(test, 0, 1), atst = (int)bits(test, 1, 3), afail = (int)bits(test, 12, 2);
    uint32_t aref = bits(test, 4, 8);
    int key = (ate && (afail == 0 || afail == 2)) ? (atst | (int)(aref << 4)) : -2;
    if (key == st_atest) return;
    st_atest = key;
    if (key == -2) { sceGuDisable(GU_ALPHA_TEST); return; }
    static const int fn[8] = {GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL};
    sceGuEnable(GU_ALPHA_TEST);
    sceGuAlphaFunc(fn[atst], aref >= 0x80 ? 255 : (int)(aref * 2), 0xFF);
    s_atest++;
}

static inline uint32_t col2x(uint32_t c)                       /* PS2 0x80 = 1.0 -> GE 0xFF = 1.0 */
{
    uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF, a = c >> 24;
    r = r >= 0x80 ? 255 : r * 2; g = g >= 0x80 ? 255 : g * 2; b = b >= 0x80 ? 255 : b * 2; a = a >= 0x80 ? 255 : a * 2;
    return r | (g << 8) | (b << 16) | (a << 24);
}

static void ge_sprite(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t col)
{
    GeVert *v = (GeVert *)sceGuGetMemory(2 * sizeof(GeVert));
    v[0].u = u0; v[0].v = v0; v[0].color = col; v[0].x = OX + x0 * SC; v[0].y = y0 * SC; v[0].z = 0;
    v[1].u = u1; v[1].v = v1; v[1].color = col; v[1].x = OX + x1 * SC; v[1].y = y1 * SC; v[1].z = 0;
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
}

static void bind_texture(Tex *t, int part, uint32_t th_ge, const uint32_t *clut)
{
    const uint8_t *ptr = t->buf + (part ? 512 : 0);
    int tw = 1;
    uint32_t wleft = part ? t->w - 512 : (t->w < 512 ? t->w : 512);
    while (tw < (int)wleft) tw <<= 1;
    if (st_texon != 1) { sceGuEnable(GU_TEXTURE_2D); st_texon = 1; }
    if (clut != st_clut) {
        sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
        sceGuClutLoad(256 / 8, clut);
        st_clut = clut;
    }
    if (ptr != st_texptr || st_tex != (int)(t->gen ^ th_ge ^ (uint32_t)tw)) {
        sceGuTexMode(GU_PSM_T8, 0, 0, 0);
        sceGuTexImage(0, tw, (int)th_ge, (int)t->w, ptr);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexFilter(filt, filt);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuTexFlush();
        st_texptr = ptr;
        st_tex = (int)(t->gen ^ th_ge ^ (uint32_t)tw);
    }
    t->list = (uint32_t)list_id;
}

#endif   /* HLE_VITA */

#ifdef HLE_VITA
static const Tex *qs_last;                                     /* MEGAMIX-QUICKSPRITE: the texture of the last sprite drawn here */
#endif
static void draw_sprite(void)
{
    int ctxn = (int)bits(r_prim, 9, 1);
    GsCtx *c = &gctx[ctxn];
    int tme = (int)bits(r_prim, 4, 1), abe = (int)bits(r_prim, 6, 1), fst = (int)bits(r_prim, 8, 1);
    if (ctxn == 1) {                                           /* context 2: the copy to the display buffer */
        if (tme) frame_present();
        return;
    }
    if (!list_open) list_begin();
    float ofx = bits(c->xyoffset, 0, 16) / 16.0f, ofy = bits(c->xyoffset, 32, 16) / 16.0f;
    float x0 = vq[0].x / 16.0f - ofx, x1 = vq[1].x / 16.0f - ofx, y0 = vq[0].y / 16.0f - ofy, y1 = vq[1].y / 16.0f - ofy;
    float u0 = vq[0].u / 16.0f, u1 = vq[1].u / 16.0f, v0 = vq[0].v / 16.0f, v1 = vq[1].v / 16.0f;
    uint32_t col = vq[1].rgba;
    set_scissor(c);
    set_blend(abe, c->alpha);
    set_atest(c->test);
#ifndef HLE_VITA
    if (st_shade != 0) { sceGuShadeModel(GU_FLAT); st_shade = 0; }
#endif
    s_sprites++;
#if defined(HLE_VITA) && defined(HLE_MEGAMIX)
    if (mmx_heavy_list) mmx_heavy_sprite((uint32_t)tme, tme ? (uint32_t)bits(c->tex0, 0, 14) : 0, tme ? (uint32_t)bits(c->tex0, 20, 6) : 0, x0, y0, x1, y1, u0, v0, col);
#endif
    if (!tme) {
        uint32_t a = col >> 24;
        a = a >= 0x80 ? 255 : a * 2;
#ifdef HLE_VITA
        tex_off();
        sprite_depth(c, vq[1].z);                              /* MEGAMIX-ZBUF: a sprite's Z is its second vertex's */
        vgl_sprite(NULL, x0, y0, x1, y1, 0, 0, 0, 0, (col & 0xFFFFFFu) | (a << 24));
#else
        if (st_texon != 0) { sceGuDisable(GU_TEXTURE_2D); st_texon = 0; }
        ge_sprite(x0, y0, x1, y1, 0, 0, 0, 0, (col & 0xFFFFFFu) | (a << 24));
#endif
        return;
    }
    uint64_t t0 = c->tex0;
    uint32_t tbp = bits(t0, 0, 14), tbw = bits(t0, 14, 6), psm = bits(t0, 20, 6), th = 1u << bits(t0, 30, 4);
    uint32_t cbp = bits(t0, 37, 14), csm = bits(t0, 55, 1), tfx = bits(t0, 35, 2);
#ifdef HLE_VITA
    if (psm == 0 && fst && tbw && tfx <= 1) {                  /* MEGAMIX-CT32: a 32-bit texture (the movie pictures) */
        if (mv.pic && tbp == mv.bp && tbw == mv.bw) {          /* MEGAMIX-MOVIETEX */
            Tex m;
            m.w = mv.pic->stride; m.h = (mv.pic->h + 15u) & ~15u;
            bind_movie((MoviePic *)mv.pic);
            sprite_depth(c, vq[1].z);
            vgl_sprite(&m, x0, y0, x1, y1, u0, v0, u1, v1, tfx == 1 ? 0xFFFFFFFFu : col2x(col));
            return;
        }
        /* only the rows the sprite reads (the movie: 240 of the texture's 512 - the rest changes every frame) */
        float vmax = v0 > v1 ? v0 : v1;
        uint32_t hn = ((uint32_t)(vmax + 0.999f) + 7u) & ~7u;
        if (hn < 8) hn = 8;
        if (hn > th) hn = th;
        if (hn > 512) hn = 512;
        Tex *t = texture_ct32(tbp, tbw, hn);
        bind_rgba(t);
        sprite_depth(c, vq[1].z);
        vgl_sprite(t, x0, y0, x1, y1, u0, v0, u1, v1, tfx == 1 ? 0xFFFFFFFFu : col2x(col));
        return;
    }
#endif
    if (psm != 19 || !fst || !tbw || tfx > 1) {                /* only what this game uses so far */
        s_skipped++;
        static unsigned said;
        if (said++ < 8) LOG("gsge: textured sprite skipped (psm %u fst %d tbw %u tfx %u)\n", psm, fst, tbw, tfx);
        return;
    }
    if (th > 512) th = 512;
    trace_tex(tbp, tbw, cbp, u0, u1, v0, v1);
    Tex *t = texture_t8(tbp, tbw, th);
    const uint32_t *clut = clut_ct32(cbp, csm == 0);
    uint32_t vc = tfx == 1 ? 0xFFFFFFFFu : col2x(col);         /* DECAL: the texel as it is */
#ifdef HLE_VITA
    bind_texture(t, clut);                                     /* one piece: no split at u = 512 */
    sprite_depth(c, vq[1].z);                                  /* MEGAMIX-ZBUF */
    vgl_sprite(t, x0, y0, x1, y1, u0, v0, u1, v1, vc);
    qs_last = t;                                               /* MEGAMIX-QUICKSPRITE */
    return;
#endif
#ifndef HLE_VITA
    float umin = u0 < u1 ? u0 : u1, umax = u0 < u1 ? u1 : u0;
    if (umax <= 512.0f || t->w <= 512) {
        bind_texture(t, 0, th, clut);
        ge_sprite(x0, y0, x1, y1, u0, v0, u1, v1, vc);
    } else if (umin >= 512.0f) {
        bind_texture(t, 1, th, clut);
        ge_sprite(x0, y0, x1, y1, u0 - 512.0f, v0, u1 - 512.0f, v1, vc);
    } else {                                                   /* crosses u = 512: two sprites */
        float xs = x0 + (512.0f - u0) * (x1 - x0) / (u1 - u0);
        bind_texture(t, 0, th, clut);
        if (u0 < u1) ge_sprite(x0, y0, xs, y1, u0, v0, 512.0f, v1, vc);
        else         ge_sprite(xs, y0, x1, y1, 512.0f, v0, u1, v1, vc);
        bind_texture(t, 1, th, clut);
        if (u0 < u1) ge_sprite(xs, y0, x1, y1, 0.0f, v0, u1 - 512.0f, v1, vc);
        else         ge_sprite(x0, y0, xs, y1, u0 - 512.0f, v0, 0.0f, v1, vc);
    }
#endif
}

/* triangles (list 3, strip 4, fan 5): GE triangles in through mode, Gouraud when PRIM.IIP; textures PSMT8 (UV, or
   ST/Q divided per vertex); a texture wider than 512 texels only when the triangle stays on one side of u = 512 */
typedef struct { float u, v; uint32_t color; float x, y, z; } GeVertT;
static void draw_triangle(int a, int b, int cidx)
{
    int ctxn = (int)bits(r_prim, 9, 1);
    if (ctxn == 1) return;
    GsCtx *c = &gctx[ctxn];
    int iip = (int)bits(r_prim, 3, 1), tme = (int)bits(r_prim, 4, 1), abe = (int)bits(r_prim, 6, 1), fst = (int)bits(r_prim, 8, 1);
    if (!list_open) list_begin();
    float ofx = bits(c->xyoffset, 0, 16) / 16.0f, ofy = bits(c->xyoffset, 32, 16) / 16.0f;
    int idx[3] = {a, b, cidx};
    float uu[3], vv[3];
    Tex *t = NULL;
    const uint32_t *clut = NULL;
    uint32_t th = 1;
    if (tme) {
        uint64_t t0 = c->tex0;
        uint32_t tbp = bits(t0, 0, 14), tbw = bits(t0, 14, 6), psm = bits(t0, 20, 6), tfx = bits(t0, 35, 2);
        uint32_t tw = 1u << bits(t0, 26, 4);
        th = 1u << bits(t0, 30, 4);
        if (psm != 19 || !tbw || tfx > 1) { s_tri_skipped++; return; }
        for (int i = 0; i < 3; i++) {
            if (fst) { uu[i] = vq[idx[i]].u / 16.0f; vv[i] = vq[idx[i]].v / 16.0f; }
            else {
                float q = vq[idx[i]].q != 0.0f ? vq[idx[i]].q : 1.0f;
                uu[i] = vq[idx[i]].s / q * (float)tw; vv[i] = vq[idx[i]].t / q * (float)th;
            }
        }
        if (th > 512) th = 512;
        /* MEGAMIX-TEXCACHE: the same texture as the last triangle with no GS write since (the VU1 menu meshes: ~1700
           triangles a frame on one texture) - no slot / texture / CLUT search */
        static uint64_t c_tex0; static uint32_t c_gen, c_th; static int c_list; static Tex *c_t; static const uint32_t *c_clut;
        if (c_t && c_tex0 == t0 && c_gen == gen && c_list == list_id && c_th == th) { t = c_t; clut = c_clut; }
        else {
            t = texture_t8(tbp, tbw, th);
            clut = clut_ct32(bits(t0, 37, 14), bits(t0, 55, 1) == 0);
            c_tex0 = t0; c_gen = gen; c_list = list_id; c_th = th; c_t = t; c_clut = clut;
        }
    }
    int part = 0;
#ifndef HLE_VITA
    if (t && t->w > 512) {
        int lo = uu[0] <= 512.0f && uu[1] <= 512.0f && uu[2] <= 512.0f;
        int hi = uu[0] >= 512.0f && uu[1] >= 512.0f && uu[2] >= 512.0f;
        if (!lo && !hi) { s_tri_skipped++; return; }
        part = hi;
    }
#endif
    (void)part;
    set_scissor(c);
    set_blend(abe, c->alpha);
    set_atest(c->test);
    uint32_t tfx = bits(c->tex0, 35, 2);
#ifdef HLE_VITA
    z_flat = vq[a].z == vq[b].z && vq[b].z == vq[cidx].z ? flat_class(c, vq[a].z) : 0;   /* MEGAMIX-ZFLAT */
    set_depth(c);                                              /* MEGAMIX-ZBUF */
    z_flat = 0;
    if (t) bind_texture(t, clut);
    else tex_off();
    {
        float iw = t ? 1.0f / (float)t->w : 0.0f, ih = t ? 1.0f / (float)t->h : 0.0f;
        for (int i = 0; i < 3; i++) {                          /* flat shading: every vertex has the last one's colour */
            uint32_t col = vq[iip ? idx[i] : idx[2]].rgba;
            if (t) col = tfx == 1 ? 0xFFFFFFFFu : col2x(col);
            else { uint32_t al = col >> 24; al = al >= 0x80 ? 255 : al * 2; col = (col & 0xFFFFFFu) | (al << 24); }
            g_z = zdepth(vq[idx[i]].z);
            vb_put(g_ox + (vq[idx[i]].x / 16.0f - ofx) * g_scx, g_oy + (vq[idx[i]].y / 16.0f - ofy) * g_scy,
                   t ? uu[i] * iw : 0.0f, t ? vv[i] * ih : 0.0f, fix_alpha(col));
        }
    }
    s_tris++;
    return;
#else
    int shade = iip ? 1 : 0;
    if (shade != st_shade) { sceGuShadeModel(shade ? GU_SMOOTH : GU_FLAT); st_shade = shade; }
    if (t) bind_texture(t, part, th, clut);
    else if (st_texon != 0) { sceGuDisable(GU_TEXTURE_2D); st_texon = 0; }
    GeVertT *v = (GeVertT *)sceGuGetMemory(3 * sizeof(GeVertT));
    for (int i = 0; i < 3; i++) {
        uint32_t col = vq[iip ? idx[i] : idx[2]].rgba;
        if (t) col = tfx == 1 ? 0xFFFFFFFFu : col2x(col);
        else { uint32_t al = col >> 24; al = al >= 0x80 ? 255 : al * 2; col = (col & 0xFFFFFFu) | (al << 24); }
        v[i].u = t ? uu[i] - (part ? 512.0f : 0.0f) : 0.0f; v[i].v = t ? vv[i] : 0.0f;
        v[i].color = col;
        v[i].x = OX + (vq[idx[i]].x / 16.0f - ofx) * SC; v[i].y = (vq[idx[i]].y / 16.0f - ofy) * SC; v[i].z = 0;
    }
    sceGuDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 3, 0, v);
    s_tris++;
#endif
}

static int fan_anchor;
static void vertex_kick(int x, int y, int draw)               /* MEGAMIX-ADC: draw = 0: queued, nothing drawn */
{
    uint32_t pt = bits(r_prim, 0, 3);
    if (pt >= 3 && pt <= 5) {                                  /* triangles */
        int i = nv < 3 ? nv : 2;
        if (nv >= 3) {
            if (pt == 5) vq[1] = vq[2];                        /* fan: keep the anchor (0) and the last vertex */
            else { vq[0] = vq[1]; vq[1] = vq[2]; }
        }
        vq[i].x = x; vq[i].y = y;
        vq[i].u = bits(r_uv, 0, 14); vq[i].v = bits(r_uv, 16, 14);
        { uint32_t sb = (uint32_t)r_st, tb = (uint32_t)(r_st >> 32); memcpy(&vq[i].s, &sb, 4); memcpy(&vq[i].t, &tb, 4); }
        vq[i].q = r_q;
        vq[i].rgba = (uint32_t)r_rgbaq;
        vq[i].z = r_z;
        nv = i + 1;
        if (nv == 3) {
            if (draw) draw_triangle(0, 1, 2);
            if (pt == 3) nv = 0;
        }
        (void)fan_anchor;
        return;
    }

    int i = nv < 2 ? nv : 1;
    if (nv >= 2) { vq[0] = vq[1]; i = 1; }
    vq[i].x = x; vq[i].y = y;
    vq[i].u = bits(r_uv, 0, 14); vq[i].v = bits(r_uv, 16, 14);
    vq[i].rgba = (uint32_t)r_rgbaq;
    vq[i].z = r_z;
    nv = i + 1;
    if (pt == 6) {
        if (nv == 2) { if (draw) draw_sprite(); nv = 0; }
    } else {
        s_other_prim++;
        static unsigned said;
        if (said++ < 4) LOG("gsge: primitive type %u not drawn yet\n", bits(r_prim, 0, 3));
    }
}

static void write_reg(uint32_t adr, uint64_t v)
{
    switch (adr) {
    case 0x00: r_prim = v; nv = 0; break;
    case 0x01: r_rgbaq = v; { uint32_t qb = (uint32_t)(v >> 32); memcpy(&r_q, &qb, 4); } break;
    case 0x03: r_uv = v; break;
    case 0x04: case 0x05:
        r_z = adr == 0x04 ? bits(v, 32, 24) : (uint32_t)(v >> 32);
        vertex_kick((int)bits(v, 0, 16), (int)bits(v, 16, 16), 1); break;
    case 0x0C: case 0x0D:                                                                       /* XYZF3 / XYZ3 */
        r_z = adr == 0x0C ? bits(v, 32, 24) : (uint32_t)(v >> 32);
        vertex_kick((int)bits(v, 0, 16), (int)bits(v, 16, 16), 0); break;
    case 0x4E: case 0x4F: gctx[adr - 0x4E].zbuf = v; break;                                     /* MEGAMIX-ZBUF */
    case 0x06: case 0x07: gctx[adr - 0x06].tex0 = v; break;
    case 0x08: case 0x09: gctx[adr - 0x08].clamp = v; break;
    case 0x18: case 0x19: gctx[adr - 0x18].xyoffset = v; break;
    case 0x40: case 0x41: gctx[adr - 0x40].scissor = v; break;
    case 0x42: case 0x43: gctx[adr - 0x42].alpha = v; break;
    case 0x47: case 0x48: gctx[adr - 0x47].test = v; break;
    case 0x02: r_st = v; break;
    case 0x4C: case 0x4D: gctx[adr - 0x4C].frame = v; break;
    case 0x50: r_bitbltbuf = v; break;
    case 0x51: r_trxpos = v; break;
    case 0x52: r_trxreg = v; break;
    case 0x53: if (bits(v, 0, 2) == 0) xfer_start(); break;
    default: break;
    }
}

#ifdef HLE_VITA
/* MEGAMIX-FASTTRI */
static int tag_fast;                                           /* the open tag has only vertex registers */
/* MEGAMIX-QUICKSPRITE: the game's own sprite library sends every sprite as the same packet of 9 quadwords (TEX0, ALPHA,
 * colour, UV, XYZ, UV, XYZ, ALPHA). When one follows another with the same texture and blending and nothing in between,
 * the state is there already: only the six vertices are made (some songs start with 1,216 of them a frame). */
static struct { int ok, flat; uint64_t tex0, alpha; const Tex *t; int list; uint32_t gen; float iw, ih, ofx, ofy; uint32_t decal; } qs;
static inline uint64_t qs_u64(const uint8_t *qw, int k) { uint64_t v; memcpy(&v, qw + 8 * k, 8); return v; }
static void qs_forget(void) { qs.ok = 0; }
static int qs_shape(const uint8_t *qw)
{
    return qs_u64(qw, 0) == 0x10ab400000008008ull && qs_u64(qw, 1) == 0xE && qs_u64(qw, 3) == 0x06 && qs_u64(qw, 5) == 0x42 &&
           qs_u64(qw, 7) == 0x01 && qs_u64(qw, 9) == 0x03 && qs_u64(qw, 11) == 0x05 && qs_u64(qw, 13) == 0x03 &&
           qs_u64(qw, 15) == 0x05 && qs_u64(qw, 17) == 0x42;
}
static int qs_draw(const uint8_t *qw)                          /* 0: not the same state, the general path */
{
    if (!list_open || qs.list != list_id || qs.gen != gen || st_texptr != (const void *)qs.t || st_sc[0] < 0) return 0;
    uint64_t z1 = qs_u64(qw, 14);
    if (qs_u64(qw, 2) != qs.tex0 || qs_u64(qw, 4) != qs.alpha || flat_class(&gctx[0], (uint32_t)(z1 >> 32)) != qs.flat) return 0;
#ifdef HLE_MEGAMIX
    if (mmx_heavy_list) return 0;
#endif
    uint64_t col = qs_u64(qw, 6), uv0 = qs_u64(qw, 8), z0 = qs_u64(qw, 10), uv1 = qs_u64(qw, 12);
    float x0 = (float)(int)(z0 & 0xFFFF) / 16.0f - qs.ofx, y0 = (float)(int)(z0 >> 16 & 0xFFFF) / 16.0f - qs.ofy;
    float x1 = (float)(int)(z1 & 0xFFFF) / 16.0f - qs.ofx, y1 = (float)(int)(z1 >> 16 & 0xFFFF) / 16.0f - qs.ofy;
    float u0 = (float)(int)(uv0 & 0x3FFF) / 16.0f * qs.iw, v0 = (float)(int)(uv0 >> 16 & 0x3FFF) / 16.0f * qs.ih;
    float u1 = (float)(int)(uv1 & 0x3FFF) / 16.0f * qs.iw, v1 = (float)(int)(uv1 >> 16 & 0x3FFF) / 16.0f * qs.ih;
    float X0 = g_ox + x0 * g_scx, X1 = g_ox + x1 * g_scx, Y0 = g_oy + y0 * g_scy, Y1 = g_oy + y1 * g_scy;
    uint32_t vc = fix_alpha(qs.decal ? 0xFFFFFFFFu : col2x((uint32_t)col));
    g_z = zdepth((uint32_t)(z1 >> 32));
    if (vb_n + 6 > VB_MAX) {
        vb_put(X0, Y0, u0, v0, vc); vb_put(X1, Y0, u1, v0, vc); vb_put(X0, Y1, u0, v1, vc);
        vb_put(X1, Y0, u1, v0, vc); vb_put(X1, Y1, u1, v1, vc); vb_put(X0, Y1, u0, v1, vc);
    } else {
        VglVert *p = &vb[vb_n];
        const float z = g_z;
        vb_n += 6;
#define QV(i, X, Y, U, V) p[i].x = X; p[i].y = Y; p[i].z = z; p[i].u = U; p[i].v = V; p[i].color = vc;
        QV(0, X0, Y0, u0, v0) QV(1, X1, Y0, u1, v0) QV(2, X0, Y1, u0, v1) QV(3, X1, Y0, u1, v0) QV(4, X1, Y1, u1, v1) QV(5, X0, Y1, u0, v1)
#undef QV
    }
    s_sprites++;
    /* the registers as the packet leaves them */
    r_rgbaq = col;
    { uint32_t qb = (uint32_t)(col >> 32); memcpy(&r_q, &qb, 4); }
    r_uv = uv1;
    r_z = (uint32_t)(z1 >> 32);
    gctx[0].alpha = qs_u64(qw, 16);
    return 1;
}
static uint64_t c2_tex0; static uint32_t c2_gen, c2_th; static int c2_list; static Tex *c2_t; static const uint32_t *c2_clut;
static uint32_t fast_tris(const uint8_t *qw, uint32_t avail)   /* -> quadwords used (0: the general path) */
{
    uint32_t pt = bits(r_prim, 0, 3);
    if (pt < 3 || pt > 5 || bits(r_prim, 9, 1)) return 0;
    uint32_t nreg = (uint32_t)tag.nreg, loops = avail / nreg;
    if (loops > tag.loops) loops = tag.loops;
    if (!loops) return 0;
    GsCtx *c = &gctx[0];
    int iip = (int)bits(r_prim, 3, 1), tme = (int)bits(r_prim, 4, 1), abe = (int)bits(r_prim, 6, 1), fst = (int)bits(r_prim, 8, 1);
    Tex *t = NULL;
    const uint32_t *clut = NULL;
    float tw = 1.0f, thf = 1.0f;
    if (tme) {
        uint64_t t0 = c->tex0;
        uint32_t tbp = bits(t0, 0, 14), tbw = bits(t0, 14, 6), psm = bits(t0, 20, 6), tfx0 = bits(t0, 35, 2);
        uint32_t th = 1u << bits(t0, 30, 4);
        if (psm != 19 || !tbw || tfx0 > 1) return 0;
        tw = (float)(1u << bits(t0, 26, 4));
        thf = (float)th;
        if (th > 512) th = 512;
        if (c2_t && c2_tex0 == t0 && c2_gen == gen && c2_list == list_id && c2_th == th) { t = c2_t; clut = c2_clut; }
        else {
            t = texture_t8(tbp, tbw, th);
            clut = clut_ct32(bits(t0, 37, 14), bits(t0, 55, 1) == 0);
            c2_tex0 = t0; c2_gen = gen; c2_list = list_id; c2_th = th; c2_t = t; c2_clut = clut;
        }
    }
    if (!list_open) list_begin();
    set_scissor(c);
    set_blend(abe, c->alpha);
    set_atest(c->test);
    if (nv == 0) {                                             /* MEGAMIX-ZFLAT: one Z in the whole run? */
        uint32_t z0 = 0, any = 0, same = 1;
        for (uint32_t k = 0; k < loops * nreg && same; k++) {
            uint32_t reg = tag.regs[k % nreg], w;
            if (reg < 4) continue;
            memcpy(&w, qw + 16 * k + 8, 4);
            if (reg == 0x4 || reg == 0xC) w = (w >> 4) & 0xFFFFFFu;
            if (!any) { any = 1; z0 = w; } else same = w == z0;
        }
        if (any && same) z_flat = flat_class(c, z0);
    }
    set_depth(c);                                              /* MEGAMIX-ZBUF */
    z_flat = 0;
    uint32_t tfx = bits(c->tex0, 35, 2);
    if (t) bind_texture(t, clut);
    else tex_off();
    float ofx = bits(c->xyoffset, 0, 16) / 16.0f, ofy = bits(c->xyoffset, 32, 16) / 16.0f;
    float ax = g_scx / 16.0f, bx = g_ox - ofx * g_scx, ay = g_scy / 16.0f, by = g_oy - ofy * g_scy;
    float iw = t ? 1.0f / (float)t->w : 0.0f, ih = t ? 1.0f / (float)t->h : 0.0f;
    float su = fst ? iw / 16.0f : tw * iw, sv = fst ? ih / 16.0f : thf * ih;
    uint32_t last_raw = 0, last_col = 0;
    int have_col = 0;
#define FT_PREP(dst, src) do {                                                                          \
        (dst).x = (float)(src).x * ax + bx; (dst).y = (float)(src).y * ay + by; (dst).z = zdepth((src).z); \
        if (!t) { (dst).u = (dst).v = 0.0f; }                                                           \
        else if (fst) { (dst).u = (float)(src).u * su; (dst).v = (float)(src).v * sv; }                 \
        else { float q_ = (src).q != 0.0f ? (src).q : 1.0f; (dst).u = (src).s / q_ * su; (dst).v = (src).t / q_ * sv; } \
        uint32_t raw_ = (src).rgba;                                                                     \
        if (!have_col || raw_ != last_raw) {                                                            \
            uint32_t col_ = raw_;                                                                       \
            if (t) col_ = tfx == 1 ? 0xFFFFFFFFu : col2x(col_);                                         \
            else { uint32_t al_ = col_ >> 24; al_ = al_ >= 0x80 ? 255 : al_ * 2; col_ = (col_ & 0xFFFFFFu) | (al_ << 24); } \
            last_raw = raw_; last_col = fix_alpha(col_); have_col = 1;                                  \
        }                                                                                               \
        (dst).color = last_col;                                                                         \
    } while (0)
    /* the vertex queue as a ring (no copies): list - slots 0..2; strip - slot h is the oldest / the next one written;
       fan - slot 0 the anchor, slot older (1 / 2) the next one written. Back into vq[] (oldest first) at the end. */
    __typeof__(vq[0]) R[3];
    VglVert P[3];
    int n = nv < 3 ? nv : 3, h = n == 3 ? 0 : n, older = 1;
    for (int k = 0; k < n; k++) { R[k] = vq[k]; FT_PREP(P[k], R[k]); }
    uint64_t st = r_st, rgbaq = r_rgbaq, uv = r_uv;
    float rq = r_q;
    const uint8_t *q = qw;
    uint32_t l = 0;
    if (pt == 3 && n == 0 && nreg == 3 && tag.regs[0] == 0x2 && tag.regs[1] == 0x1 && (tag.regs[2] == 0x4 || tag.regs[2] == 0x5) &&
        t && !fst) {
        /* the VU1 meshes: ST, RGBAQ, XYZF2 per vertex, triangle lists - 3 vertices = one triangle, nothing queued */
        uint32_t ntri = loops / 3;
        for (uint32_t k = 0; k < ntri; k++, l += 3) {
            VglVert *o;
            if (vb_n + 3 > VB_MAX) vb_flush();
            o = &vb[vb_n];
            uint64_t hi2 = 0;
            for (int j = 0; j < 3; j++, q += 48) {
                uint64_t s0, s1, c0, c1, x0;
                memcpy(&s0, q, 8); memcpy(&s1, q + 8, 8);
                memcpy(&c0, q + 16, 8); memcpy(&c1, q + 24, 8);
                memcpy(&x0, q + 32, 8); memcpy(&hi2, q + 40, 8);
                float fs, ft, fq;
                uint32_t sb = (uint32_t)s0, tb = (uint32_t)(s0 >> 32), qb = (uint32_t)s1;
                memcpy(&fs, &sb, 4); memcpy(&ft, &tb, 4); memcpy(&fq, &qb, 4);
                uint32_t raw = (uint32_t)(c0 & 0xFF) | (uint32_t)((c0 >> 32 & 0xFF) << 8) | (uint32_t)((c1 & 0xFF) << 16) |
                               (uint32_t)((c1 >> 32 & 0xFF) << 24);
                float iq = 1.0f / (fq != 0.0f ? fq : 1.0f);
                o[j].z = zdepth(tag.regs[2] == 0x4 ? (uint32_t)(hi2 >> 4) & 0xFFFFFFu : (uint32_t)hi2);   /* MEGAMIX-ZBUF */
                o[j].x = (float)(int)(x0 & 0xFFFF) * ax + bx;
                o[j].y = (float)(int)((x0 >> 32) & 0xFFFF) * ay + by;
                o[j].u = fs * iq * su;
                o[j].v = ft * iq * sv;
                if (!have_col || raw != last_raw) {
                    uint32_t col = tfx == 1 ? 0xFFFFFFFFu : col2x(raw);
                    last_raw = raw; last_col = fix_alpha(col); have_col = 1;
                }
                o[j].color = last_col;
                st = s0; rq = fq; rgbaq = raw;
                r_z = tag.regs[2] == 0x4 ? (uint32_t)(hi2 >> 4) & 0xFFFFFFu : (uint32_t)hi2;
            }
            if ((hi2 >> 47) & 1) continue;                     /* the last vertex with ADC: not drawn */
            if (!iip) o[0].color = o[1].color = o[2].color;
            vb_n += 3;
            s_tris++;
        }
    }
    for (; l < loops; l++) {
        for (uint32_t ri = 0; ri < nreg; ri++, q += 16) {
            uint64_t lo, hi;
            memcpy(&lo, q, 8);
            memcpy(&hi, q + 8, 8);
            uint32_t reg = tag.regs[ri];
            if (reg == 0x1) { rgbaq = (lo & 0xFF) | ((lo >> 32 & 0xFF) << 8) | ((hi & 0xFF) << 16) | ((hi >> 32 & 0xFF) << 24); continue; }
            if (reg == 0x2) { st = lo; uint32_t qb = (uint32_t)hi; memcpy(&rq, &qb, 4); continue; }
            if (reg == 0x3) { uv = (lo & 0x3FFF) | ((lo >> 32 & 0x3FFF) << 16); continue; }
            /* 0x4 / 0x5 XYZF2 / XYZ2 (the ADC bit: queued only), 0xC / 0xD XYZF3 / XYZ3 (queued only) */
            int draw = (reg == 0x4 || reg == 0x5) && !((hi >> 47) & 1);
            int s;
            if (pt == 3) s = n;
            else if (pt == 4) { s = h; h = h == 2 ? 0 : h + 1; }
            else if (n < 3) s = n;
            else { s = older; older = 3 - older; }
            R[s].x = (int)(lo & 0xFFFF); R[s].y = (int)((lo >> 32) & 0xFFFF);
            R[s].u = (uint32_t)uv & 0x3FFF; R[s].v = (uint32_t)(uv >> 16) & 0x3FFF;
            { uint32_t sb = (uint32_t)st, tb = (uint32_t)(st >> 32); memcpy(&R[s].s, &sb, 4); memcpy(&R[s].t, &tb, 4); }
            R[s].q = rq;
            R[s].rgba = (uint32_t)rgbaq;
            R[s].z = r_z = (reg == 0x4 || reg == 0xC) ? (uint32_t)(hi >> 4) & 0xFFFFFFu : (uint32_t)hi;   /* MEGAMIX-ZBUF */
            FT_PREP(P[s], R[s]);
            if (n < 3) n++;
            if (n == 3) {
                if (draw) {
                    if (vb_n + 3 > VB_MAX) vb_flush();
                    VglVert *o = &vb[vb_n];
                    o[0] = P[0]; o[1] = P[1]; o[2] = P[2];
                    if (!iip) o[0].color = o[1].color = o[2].color = P[s].color;   /* flat: the last vertex's colour */
                    vb_n += 3;
                    s_tris++;
                }
                if (pt == 3) n = 0;
            }
        }
    }
    r_st = st; r_rgbaq = rgbaq; r_uv = uv; r_q = rq;
    if (n < 3 || pt == 3) for (int k = 0; k < n; k++) vq[k] = R[k];
    else if (pt == 4) { vq[0] = R[h]; vq[1] = R[h == 2 ? 0 : h + 1]; vq[2] = R[h == 0 ? 2 : h - 1]; }
    else { vq[0] = R[0]; vq[1] = R[older]; vq[2] = R[3 - older]; }
    nv = n;
#undef FT_PREP
    tag.loops -= loops;
    if (!tag.loops) tag.on = 0;
    return loops * nreg;
}
#endif

#ifdef HLE_VITA
#include "gsge_mesh.h"                                         /* MEGAMIX-MESH */
_Static_assert(sizeof(GsMeshVert) == sizeof(VglVert), "mesh vertex");
static Tex *mesh_tex(const uint32_t **clut)
{
    uint64_t t0 = gctx[0].tex0;
    uint32_t tbw = bits(t0, 14, 6), th = 1u << bits(t0, 30, 4);
    if (bits(t0, 20, 6) != 19 || !tbw || bits(t0, 35, 2) > 1) return NULL;
    if (th > 512) th = 512;
    if (!(c2_t && c2_tex0 == t0 && c2_gen == gen && c2_list == list_id && c2_th == th)) {
        c2_t = texture_t8(bits(t0, 0, 14), tbw, th);
        c2_clut = clut_ct32(bits(t0, 37, 14), bits(t0, 55, 1) == 0);
        c2_tex0 = t0; c2_gen = gen; c2_list = list_id; c2_th = th;
    }
    *clut = c2_clut;
    return c2_t;
}
int gsge_mesh_state(GsMesh *m)
{
    memset(m, 0, sizeof *m);
    if (!on || tag.on || (xf.on && defer)) return 0;
    const GsCtx *c = &gctx[0];
    const uint32_t *clut;
    Tex *t = mesh_tex(&clut);
    if (!t) return 0;
    float ofx = bits(c->xyoffset, 0, 16) / 16.0f, ofy = bits(c->xyoffset, 32, 16) / 16.0f;
    m->ax = g_scx / 16.0f; m->bx = g_ox - ofx * g_scx;
    m->ay = g_scy / 16.0f; m->by = g_oy - ofy * g_scy;
    m->su = (float)(1u << bits(c->tex0, 26, 4)) / (float)t->w;
    m->sv = (float)(1u << bits(c->tex0, 30, 4)) / (float)t->h;
    uint32_t zpsm = bits(c->zbuf, 24, 4);
    m->z_max = zpsm == 0 ? 0xFFFFFFFFu : zpsm == 1 ? 0xFFFFFFu : 0xFFFFu;
    m->z_scale = zpsm == 0 ? 1.0f / 4294967296.0f : zpsm == 1 ? 1.0f / 16777216.0f : 1.0f / 65536.0f;
    m->decal = bits(c->tex0, 35, 2) == 1;
    uint32_t ab = (uint32_t)c->alpha & 0xFF, fix = bits(c->alpha, 32, 8);
    m->fix = ab == 0x64 || ab == 0x68 ? (fix >= 0x80 ? 255 : (int)fix * 2) : -1;   /* as set_blend's blend_fix */
    return 1;
}
int gsge_mesh_convert(const GsMesh *m, const uint8_t *q, uint32_t nqw, GsMeshVert *out, uint32_t cap, uint32_t *prim)
{
    uint32_t n = 0, pr = 0, have = 0, lraw = 0, lcol = 0;
    const uint8_t *end = q + 16u * nqw;
    while (q + 16 <= end) {
        uint64_t lo, hi;
        memcpy(&lo, q, 8); memcpy(&hi, q + 8, 8);
        q += 16;
        uint32_t nloop = (uint32_t)lo & 0x7FFF, nreg = bits(lo, 60, 4);
        if (bits(lo, 46, 1)) { pr = bits(lo, 47, 11); have = 1; }
        if (!nloop) continue;
        uint32_t pt = pr & 7;
        /* only ST, RGBAQ, XYZF2 / XYZ2 triangles, textured by ST, context 1 */
        if (!have || bits(lo, 58, 2) || nreg != 3 || ((uint32_t)hi & 0xFF) != 0x12 || pt < 3 || pt > 5 ||
            (pr & 0x310) != 0x010) return -1;
        uint32_t zreg = bits(hi, 8, 4);
        if (zreg != 4 && zreg != 5) return -1;
        if (*prim == 0xFFFFFFFFu) { *prim = pr & ~7u; }
        else if (*prim != (pr & ~7u)) return -1;
        if (q + 48u * nloop > end) return -1;
        if (n + 3u * nloop > cap) return -2;
        int iip = (pr >> 3) & 1, fix = (pr >> 6) & 1 ? m->fix : -1;
        GsMeshVert P[3];
        uint32_t k = 0, older = 1, h = 0;
        for (uint32_t l = 0; l < nloop; l++, q += 48) {
            float st[3];
            uint32_t c[4], x[4], s;
            memcpy(st, q, 12); memcpy(c, q + 16, 16); memcpy(x, q + 32, 16);
            if (pt == 3) s = k;
            else if (pt == 4) { s = h; h = h == 2 ? 0 : h + 1; }
            else if (k < 3) s = k;
            else { s = older; older = 3 - older; }
            GsMeshVert *p = &P[s];
            float iq = 1.0f / (st[2] != 0.0f ? st[2] : 1.0f);
            uint32_t z = zreg == 4 ? (x[2] >> 4) & 0xFFFFFFu : x[2];
            if (z > m->z_max) z = m->z_max;
            p->x = (float)(int)(x[0] & 0xFFFF) * m->ax + m->bx;
            p->y = (float)(int)(x[1] & 0xFFFF) * m->ay + m->by;
            p->z = 0.9995f * (1.0f - 2.0f * ((float)z * m->z_scale));
            p->u = st[0] * iq * m->su;
            p->v = st[1] * iq * m->sv;
            uint32_t raw = (c[0] & 0xFF) | (c[1] & 0xFF) << 8 | (c[2] & 0xFF) << 16 | (c[3] & 0xFF) << 24;
            if (raw != lraw || !lcol) {
                lraw = raw;
                lcol = m->decal ? 0xFFFFFFFFu : col2x(raw);
                if (fix >= 0) lcol = (lcol & 0xFFFFFFu) | (uint32_t)fix << 24;
            }
            p->color = lcol;
            if (k < 3) k++;
            if (k == 3) {
                if (!((x[3] >> 15) & 1)) {                     /* no ADC */
                    out[n] = P[0]; out[n + 1] = P[1]; out[n + 2] = P[2];
                    if (!iip) out[n].color = out[n + 1].color = out[n + 2].color = p->color;
                    n += 3;
                }
                if (pt == 3) k = 0;
            }
        }
    }
    return (int)n;
}
void gsge_mesh_draw(const GsMeshVert *v, uint32_t n, uint32_t prim)
{
    uint32_t t0us = sceKernelGetSystemTimeLow();
    const GsCtx *c = &gctx[0];
    const uint32_t *clut;
    r_prim = prim | 3; nv = 0;
    Tex *t = n ? mesh_tex(&clut) : NULL;
    if (!t) return;
    qs.ok = 0;                                                 /* MEGAMIX-QUICKSPRITE: another state from here */
    if (!list_open) list_begin();
    set_scissor(c);
    set_blend((int)(prim >> 6) & 1, c->alpha);
    set_atest(c->test);
    set_depth(c);
    bind_texture(t, clut);
    vb_flush();
    for (uint32_t k = 0; k < n; k += VB_MAX) {
        const GsMeshVert *p = v + k;
        uint32_t m = n - k < VB_MAX ? n - k : VB_MAX;
        glVertexPointer(3, GL_FLOAT, sizeof(VglVert), &p->x);
        glTexCoordPointer(2, GL_FLOAT, sizeof(VglVert), &p->u);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(VglVert), &p->color);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)m);
        s_draws++;
    }
    s_tris += n / 3;
    t_upload += sceKernelGetSystemTimeLow() - t0us;
}
#endif

static void gif_qword(const uint8_t *q)
{
    uint64_t lo, hi;
    memcpy(&lo, q, 8);
    memcpy(&hi, q + 8, 8);
    if (!tag.on) {
        uint32_t nloop = bits(lo, 0, 15);
        tag.flg = (int)bits(lo, 58, 2);
        tag.nreg = (int)bits(lo, 60, 4);
        if (!tag.nreg) tag.nreg = 16;
        for (int i = 0; i < 16; i++) tag.regs[i] = (uint8_t)((hi >> (4 * i)) & 0xF);
        if (bits(lo, 46, 1)) write_reg(0x00, bits(lo, 47, 11));
#ifdef HLE_VITA
        tag_fast = tag.flg == 0;                               /* MEGAMIX-FASTTRI: only vertex registers? */
        for (int i = 0; i < tag.nreg && tag_fast; i++) {
            uint32_t r = tag.regs[i];
            tag_fast = (r >= 0x1 && r <= 0x5) || r == 0xC || r == 0xD;
        }
        { static int off = -1; if (off < 0) { const char *e = hle_cfg_get("gsge_fasttri"); off = e && *e == '0'; } if (off) tag_fast = 0; }
#endif
        if (!nloop) return;
        tag.ri = 0;
        tag.loops = tag.flg == 0 ? nloop : tag.flg == 1 ? (nloop * (uint32_t)tag.nreg + 1) / 2 : nloop;
        tag.on = 1;
        return;
    }
    if (tag.flg == 0) {                                        /* PACKED */
        uint32_t r = tag.regs[tag.ri];
        switch (r) {
        case 0x0: write_reg(0x00, lo & 0x7FF); break;
        case 0x1: r_rgbaq = (lo & 0xFF) | ((lo >> 32 & 0xFF) << 8) | ((hi & 0xFF) << 16) | ((hi >> 32 & 0xFF) << 24); break;
        case 0x2: r_st = lo; { uint32_t qb = (uint32_t)hi; memcpy(&r_q, &qb, 4); } break;
        case 0x3: r_uv = (lo & 0x3FFF) | ((lo >> 32 & 0x3FFF) << 16); break;
        case 0x4: case 0x5:
            r_z = r == 0x4 ? (uint32_t)(hi >> 4) & 0xFFFFFFu : (uint32_t)hi;   /* MEGAMIX-ZBUF */
            vertex_kick((int)(lo & 0xFFFF), (int)((lo >> 32) & 0xFFFF), !bits(hi, 47, 1));
            break;
        case 0xC: case 0xD:
            r_z = r == 0xC ? (uint32_t)(hi >> 4) & 0xFFFFFFu : (uint32_t)hi;
            vertex_kick((int)(lo & 0xFFFF), (int)((lo >> 32) & 0xFFFF), 0);
            break;
        case 0x6: write_reg(0x06, lo); break;
        case 0x7: write_reg(0x07, lo); break;
        case 0x8: write_reg(0x08, lo); break;
        case 0x9: write_reg(0x09, lo); break;
        case 0xE: write_reg((uint32_t)(hi & 0xFF), lo); break;
        default: break;
        }
        if (++tag.ri >= tag.nreg) { tag.ri = 0; if (!--tag.loops) tag.on = 0; }
    } else if (tag.flg == 1) {                                 /* REGLIST: not used by this game - skipped */
        if (!--tag.loops) tag.on = 0;
    } else {                                                   /* IMAGE: handled in bulk by the caller */
        if (!--tag.loops) tag.on = 0;
    }
}

void hle_pack_gif_data(const uint8_t *qw, uint32_t nqw, uint32_t madr)
{
    (void)madr;
    if (!on) return;
    dump_gif(qw, nqw, madr);
#ifdef HLE_VITA
    int quick = nqw == 9 && !tag.on && qs_shape(qw);           /* MEGAMIX-QUICKSPRITE */
    if (quick && qs.ok && qs_draw(qw)) return;
    qs.ok = 0;
    qs_last = NULL;
#endif
    uint32_t t0 = sceKernelGetSystemTimeLow();
#if defined(HLE_VITA) && defined(HLE_MEGAMIX)
    mmx_in_gif = 1;
#endif
    for (uint32_t i = 0; i < nqw;) {
        if (tag.on && tag.flg >= 2) {                          /* IMAGE data: the whole run at once */
            uint32_t n = nqw - i < tag.loops ? nqw - i : tag.loops;
            if (xf.on) image_run(qw + 16u * i, n, madr + 16u * i);
            tag.loops -= n;
            if (!tag.loops) tag.on = 0;
            i += n;
            continue;
        }
#ifdef HLE_VITA
        if (tag.on && tag_fast && tag.ri == 0 && tag.flg == 0) {   /* MEGAMIX-FASTTRI */
            uint32_t used = fast_tris(qw + 16u * i, nqw - i);
            if (used) { i += used; continue; }
            if (nqw - i >= (uint32_t)tag.nreg) tag_fast = 0;   /* not triangles of context 1: the general path */
        }
#endif
        gif_qword(qw + 16u * i);
        i++;
    }
    if (xf.on && defer && npend) flush_pending();             /* the source may change after this call */
#ifdef HLE_VITA
    if (quick && qs_last && !tag.on) {                         /* the next one can be quick */
        qs.ok = 1;
        qs.t = qs_last;
        qs.list = list_id;
        qs.gen = gen;
        qs.tex0 = qs_u64(qw, 2);
        qs.alpha = qs_u64(qw, 4);
        qs.decal = bits(qs.tex0, 35, 2) == 1;
        qs.flat = flat_class(&gctx[0], (uint32_t)(qs_u64(qw, 14) >> 32));
        qs.iw = 1.0f / (float)qs_last->w;
        qs.ih = 1.0f / (float)qs_last->h;
        qs.ofx = bits(gctx[0].xyoffset, 0, 16) / 16.0f;
        qs.ofy = bits(gctx[0].xyoffset, 32, 16) / 16.0f;
    }
#endif
    t_upload += sceKernelGetSystemTimeLow() - t0;
#if defined(HLE_VITA) && defined(HLE_MEGAMIX)
    mmx_in_gif = 0;
#endif
}

/* ------------------------------------------------------------------ init, shutdown, report */
static void *part_alloc(uint32_t n, const char *name)
{
#ifdef HLE_VITA
    (void)name;
    return memalign(64, n);
#else
    SceUID id = sceKernelAllocPartitionMemory(2, name, PSP_SMEM_High, n + 64, NULL);
    if (id < 0) return NULL;
    return (void *)(((uintptr_t)sceKernelGetBlockHeadAddr(id) + 63u) & ~(uintptr_t)63u);
#endif
}

#ifdef HLE_VITA
/* MEGAMIX-TEXLRU: vitaGL reads (the first time ever: compiles) the GPU program of each drawing state when it is first
   used, and keeps it until the game closes. In the middle of the game that read waits for the card, busy with the song's
   video and sound: a pause. So every state the game uses is drawn once here, as triangles with no area. */
static void prewarm(void)
{
    static const GLenum fn[7] = {GL_ALWAYS, GL_LESS, GL_LEQUAL, GL_EQUAL, GL_GEQUAL, GL_GREATER, GL_NOTEQUAL};
    static uint32_t px[64];
    uint32_t t0 = sceKernelGetSystemTimeLow();
    GLuint id;
    memset(px, 0, sizeof px);
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int tx = 0; tx < 2; tx++) {
        if (tx) glEnable(GL_TEXTURE_2D); else glDisable(GL_TEXTURE_2D);
        for (int a = 0; a < 7; a++) {
            if (a) { glEnable(GL_ALPHA_TEST); glAlphaFunc(fn[a], 0.5f); } else glDisable(GL_ALPHA_TEST);
            for (int b = 0; b < 4; b++) {
                if (b) glEnable(GL_BLEND); else glDisable(GL_BLEND);
                glBlendEquation(b == 3 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
                glBlendFunc(GL_SRC_ALPHA, b == 1 ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE);
                for (int i = 0; i < 3; i++) vb_put(0, 0, 0, 0, 0);
                vb_flush();
            }
        }
    }
    glDisable(GL_TEXTURE_2D); glDisable(GL_ALPHA_TEST); glDisable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glDeleteTextures(1, &id);
    gl_check("prewarm");
    LOG("gsge: drawing states ready in %u ms\n", (unsigned)((sceKernelGetSystemTimeLow() - t0) / 1000));
}
#endif

void gsge_init(void)
{
    const char *v = hle_cfg_get("gsge");
    if (v && atoi(v) == 0) { LOG("gsge: off (gsge = 0)\n"); return; }
#ifdef HLE_VITA
    /* Vita: the menu's "Filtro" (vita_menu.cfg; default sharp = nearest) decides, applied at the first frame */
    filt = GU_NEAREST;
#else
    if ((v = hle_cfg_get("gsge_filter")) != NULL && atoi(v) == 0) filt = GU_NEAREST;
#endif
    if ((v = hle_cfg_get("gsge_hash")) != NULL) hash_full = atoi(v) != 0;
    if ((v = hle_cfg_get("gsge_dump")) != NULL) dump_first = (uint32_t)atoi(v);
    if ((v = hle_cfg_get("gsge_dump_n")) != NULL) dump_n = (uint32_t)atoi(v);
    if ((v = hle_cfg_get("gsge_trace")) != NULL) tr_first = (uint32_t)atoi(v);
    if ((v = hle_cfg_get("gsge_trace_n")) != NULL) tr_n = (uint32_t)atoi(v);
    vram = (uint32_t *)part_alloc(VRAM_WORDS * 4, "gsge_vram");
#ifdef HLE_VITA
    while (!(texpool = (uint8_t *)part_alloc(texpool_size, "gsge_tex")) && texpool_size > (6u << 20)) texpool_size -= 2u << 20;
#else
    texpool = (uint8_t *)part_alloc(TEXPOOL, "gsge_tex");
#endif
    if (!vram || !texpool) { LOG("gsge: not enough memory - the GE renderer stays off\n"); return; }
    memset(vram, 0, VRAM_WORDS * 4);
#ifdef HLE_VITA
    if ((v = hle_cfg_get("gsge_pal")) != NULL) use_pal = atoi(v) != 0;
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, GL_FALSE, GL_FALSE);
    /* the return value is NOT a success flag: GL_TRUE = the resolution had to fall back to the display's maximum
       (vgl.c "return res_fallback") - the first Vita build read GL_FALSE as a failure and drew nothing */
    if (vglInitExtended(0x100000, SCR_W, SCR_H, 16 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE))
        LOG("gsge: vitaGL: the display resolution fell back to its maximum\n");
    vglWaitVblankStart(GL_TRUE);
    if (use_pal) {
        /* vglForceAlloc + alignment by hand (vglForceAllocAligned is missing in older vitaGL builds) */
        uint8_t *raw = (uint8_t *)vglForceAlloc(PAL_RING * 1024u + 64u, GL_TRUE);
        pal_ring = raw ? (uint32_t *)(((uintptr_t)raw + 63u) & ~(uintptr_t)63u) : NULL;
        if (!pal_ring) { use_pal = 0; LOG("gsge: no GPU memory for the palette ring - textures expanded on the CPU\n"); }
    }
    gl_check("vglInit");
    glViewport(0, 0, SCR_W, SCR_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, SCR_W, SCR_H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClearDepthf(0.0f);                                       /* MEGAMIX-ZBUF: GS Z 0 = depth 0 */
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (int i = 0; i < NTEX; i++) { tex[i].gl = 0; tex[i].gl_gen = 0xFFFFFFFFu; tex[i].pal = 0; }
    prewarm();
    menu_apply();
#else
    sceGuInit();
    sceGuStart(GU_DIRECT, glist);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, 512);
    sceGuDispBuffer(480, 272, (void *)0x88000, 512);
    sceGuDepthBuffer((void *)0x110000, 512);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuShadeModel(GU_FLAT);
    sceGuClearColor(0xFF000000u);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
#endif
    on = 1;
    list_begin();
#ifdef HLE_VITA
    LOG("gsge: vitaGL renderer on (GS 640x480 -> %dx%d centred on %dx%d; 4 MB GS memory + %u MB textures; %s, "
        "filter %s)\n", (int)(640.0f * SC), SCR_H, SCR_W, SCR_H, (unsigned)(texpool_size >> 20),
        use_pal ? "paletted textures (gsge_pal=1)" : "textures expanded on the CPU (gsge_pal=0)",
        filt == GL_LINEAR ? "linear" : "nearest");
#else
    LOG("gsge: GE renderer on (GS 640x480 -> 362x272 centred; 4 MB GS memory + 6 MB textures)\n");
#endif
}

int hle_ge_shutdown(void)
{
    if (!on) return 8;
#ifdef HLE_VITA
    vb_flush();
    on = 0;
    return 0;
#else
    int r = 0;
    if (list_open) { sceGuFinish(); sceGuSync(0, 0); list_open = 0; r |= 1; }
    sceGuTerm();
    on = 0;
    return r;
#endif
}

void gsge_report(void)
{
    if (!vram) return;
    LOG("gsge: %llu frames shown, %llu sprites, %llu mid-frame flushes, %llu other primitives, %llu sprites skipped, "
        "%llu unmapped blends\n", (unsigned long long)s_frames, (unsigned long long)s_sprites,
        (unsigned long long)s_flush, (unsigned long long)s_other_prim, (unsigned long long)s_skipped,
        (unsigned long long)s_unk_blend);
    LOG("gsge: uploads %llu px (%llu changed), texture conversions %llu (%llu texels); time: GIF + uploads %llu ms, "
        "conversions %llu ms, waiting for the GE %llu ms\n", (unsigned long long)s_upload_px,
        (unsigned long long)s_upload_changed_px, (unsigned long long)s_conv, (unsigned long long)s_conv_px,
        (unsigned long long)(t_upload / 1000), (unsigned long long)(t_conv / 1000), (unsigned long long)(t_sync / 1000));
#ifdef HLE_VITA
    LOG("gsge: vitaGL: %llu draw calls, %llu texture uploads; images kept: %u KB of %u, %llu retired, %llu made without "
        "the GS memory\n", (unsigned long long)s_draws, (unsigned long long)s_gl_uploads, (unsigned)(texpool_used >> 10),
        (unsigned)(texpool_size >> 10), (unsigned long long)s_evict, (unsigned long long)s_direct);
#endif
    LOG("gsge: %llu triangles, %llu triangles skipped, %llu alpha-test changes\n", (unsigned long long)s_tris,
        (unsigned long long)s_tri_skipped, (unsigned long long)s_atest);
    LOG("gsge: uploads %llu: %llu whole-area images already converted (cached), %llu new; %llu write-backs; "
        "%llu px hashed\n", (unsigned long long)s_xfers, (unsigned long long)s_slot_hits, (unsigned long long)s_slot_new,
        (unsigned long long)s_materialize, (unsigned long long)s_hash_px);
    if (s_frames)
        LOG("gsge: per frame: uploads %.2f ms, conversions %.2f ms, GE wait %.2f ms\n", t_upload / 1000.0 / s_frames,
            t_conv / 1000.0 / s_frames, t_sync / 1000.0 / s_frames);
}

#else   /* host build: no GE */
void gsge_init(void) {}
void gsge_report(void) {}
#endif
