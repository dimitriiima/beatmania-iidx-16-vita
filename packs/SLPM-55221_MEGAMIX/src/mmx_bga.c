/* mmx_bga.c - MEGAMIX-BGA: the game's movies (song BGAs 240x240, the 480x480 ones) decoded in software.
 *
 * PS2RC has no IPU. The game plays its movies with libmpeg (the Sony sample layout): a thread (0x133800) loops
 *     while (!sceMpegIsEnd(mp)) { frame = free slot; sceMpegGetPicture(mp, frame->rgb32, mb count); queue it; }
 * and libmpeg pulls the video elementary stream through the "no data" callback, which chains the 2 KB packets of the
 * game's video ring to the IPU (DMA channel 4, toIPU). Here:
 *   - hle_pack_ipu_data (called by hle_mmio.c, MEGAMIX-IPUTAP): the bytes of every toIPU transfer go to a FIFO; the
 *     transfer completes at once (the game sees all its packets consumed and refills the ring);
 *   - sceMpegGetPicture (0x109808) runs libmpeg2 on the FIFO (calling the game's no-data callback through libmpeg's
 *     own dispatcher 0x109a78 when it runs dry) and writes the picture as the IPU's RGB32 output: 16x16 macroblocks,
 *     left to right, top to bottom, 1024 bytes each, A = 0x80;
 *   - sceMpegIsEnd (0x109928): 1 once the sequence end code was decoded;  sceMpegReset (0x1098a8): a new stream.
 * cfg bm_movie=0: the old behaviour (movies skipped, BGA-SKIP).
 *
 * The MPEG-2 decoder is libmpeg2 0.5.1 (mpeg2_*.c, GPL v2 - see COPYING.libmpeg2).
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "hle.h"
#include "hle_cfg.h"
#include "hle_plat.h"
#include "mpeg2.h"
#include "gsge_movie.h"

void fn_00109a78(R5900Ctx *c);            /* libmpeg _sceMpegDispatchMpegCbNodata(mp): the game's no-data callback */
void fn_001098a8__guest(R5900Ctx *c);     /* sceMpegReset, original */
void fn_00133d40__guest(R5900Ctx *c);     /* the BGA queue "empty" test, original */

static int movie_mode = -1;               /* 1: decode the movies, 0: skip them (cfg bm_movie=0) */
static struct { uint8_t *b; uint32_t n, cap; } fifo, given;   /* fifo: from the DMA; given: libmpeg2 reads it */
static mpeg2dec_t *dec;
static uint32_t cur_mp;
static int ended, fed, pictures, errors, maxwait;
static uint64_t late_n;
static uint64_t dec_us, dec_n, csc_us, call_us, cb_us, call_n, wait_n;                 /* real time in libmpeg2 + the colour conversion (log every 300) */

static int movies_on(void)
{
    if (movie_mode < 0) {
        const char *v = hle_cfg_get("bm_movie");
        movie_mode = !(v && *v == '0');
        LOG("pack: MEGAMIX-BGA: movies %s (cfg bm_movie=%d)\n", movie_mode ? "decoded (libmpeg2)" : "skipped", movie_mode);
    }
    return movie_mode;
}

static int buf_room(uint8_t **b, uint32_t *cap, uint32_t need)
{
    if (need <= *cap) return 1;
    uint32_t nc = *cap ? *cap : 256 * 1024;
    while (nc < need) nc *= 2;
    uint8_t *nb = realloc(*b, nc);
    if (!nb) { LOG("pack: MEGAMIX-BGA: no memory for %u bytes of video\n", need); return 0; }
    *b = nb;
    *cap = nc;
    return 1;
}

static uint64_t ipu_bytes, ipu_xfers, cb_calls;
void hle_pack_ipu_data(const uint8_t *p, uint32_t bytes)
{
    if (!ipu_xfers++) LOG("pack: MEGAMIX-BGA: first video data to the IPU (%u bytes)\n", bytes);
    ipu_bytes += bytes;
    if (!p || !bytes || !buf_room(&fifo.b, &fifo.cap, fifo.n + bytes)) return;
    memcpy(fifo.b + fifo.n, p, bytes);
    fifo.n += bytes;
}

static void async_idle(void);
static void movie_forget(void);
static void stream_reset(uint32_t mp, const char *why)
{
    movie_forget();
    async_idle();                         /* MEGAMIX-BGATHREAD: the decoder thread stopped, its input dropped */
    if (dec) mpeg2_reset(dec, 1);
    fifo.n = 0;
    ended = fed = 0;
    if (cur_mp != mp || pictures || errors)
        LOG("pack: MEGAMIX-BGA: %s (mpeg %08x; last stream %d pictures, %d errors, %d vblanks the longest wait for "
            "data; vtime %.2f s)\n", why, mp, pictures, errors, maxwait, (double)hle_vtime / EE_HZ);
    cur_mp = mp;
    pictures = errors = maxwait = 0;
}

static inline uint8_t clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

/* sceMpegGetPicture's order: macroblock COLUMNS (the game uploads the picture as 16-pixel-wide images of the full
   height: 15 macroblocks one above the other for 240 lines) - not the raster order of the slices.
   YUV 4:2:0 -> the IPU's RGB32 macroblock layout (BT.601, video range, as the IPU's CSC): 2x2 pixels share their
   chroma terms, the multiplies come from tables, one 32-bit store per pixel (same results as the plain formula) */
static int32_t t_y[256], t_rv[256], t_gu[256], t_gv[256], t_bu[256];
static uint8_t t_clip[1024];
#define CLIP_OFS 384
static void csc_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    for (int i = 0; i < 256; i++) {
        t_y[i] = (i - 16) * 298 + 128;
        t_rv[i] = 409 * (i - 128); t_gu[i] = -100 * (i - 128); t_gv[i] = -208 * (i - 128); t_bu[i] = 516 * (i - 128);
    }
    for (int i = 0; i < 1024; i++) t_clip[i] = clip8(i - CLIP_OFS);
}
static inline uint32_t csc_px(int yv, int cr, int cg, int cb)
{
    return (uint32_t)t_clip[((yv + cr) >> 8) + CLIP_OFS] | (uint32_t)t_clip[((yv + cg) >> 8) + CLIP_OFS] << 8 |
           (uint32_t)t_clip[((yv + cb) >> 8) + CLIP_OFS] << 16 | 0x80000000u;
}
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
/* two rows of 16 pixels sharing one chroma row (8 samples): the same integer formula, 8 pixels a step */
static inline void csc_rows_neon(uint32_t *d0, uint32_t *d1, const uint8_t *y0l, const uint8_t *y1l, const uint8_t *ul,
                                 const uint8_t *vl, uint8_t alpha)
{
    uint8x8x2_t uu = vzip_u8(vld1_u8(ul), vld1_u8(ul)), vv = vzip_u8(vld1_u8(vl), vld1_u8(vl));
    const uint8x8_t a = vdup_n_u8(alpha);
    for (int half = 0; half < 2; half++) {
        int16x8_t u16 = vreinterpretq_s16_u16(vsubl_u8(uu.val[half], vdup_n_u8(128)));
        int16x8_t v16 = vreinterpretq_s16_u16(vsubl_u8(vv.val[half], vdup_n_u8(128)));
        int32x4_t crl = vmull_n_s16(vget_low_s16(v16), 409), crh = vmull_n_s16(vget_high_s16(v16), 409);
        int32x4_t cbl = vmull_n_s16(vget_low_s16(u16), 516), cbh = vmull_n_s16(vget_high_s16(u16), 516);
        int32x4_t cgl = vmlal_n_s16(vmull_n_s16(vget_low_s16(u16), -100), vget_low_s16(v16), -208);
        int32x4_t cgh = vmlal_n_s16(vmull_n_s16(vget_high_s16(u16), -100), vget_high_s16(v16), -208);
        for (int r = 0; r < 2; r++) {
            const uint8_t *yl = (r ? y1l : y0l) + 8 * half;
            int16x8_t y16 = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(yl), vdup_n_u8(16)));
            int32x4_t yvl = vmlal_n_s16(vdupq_n_s32(128), vget_low_s16(y16), 298);
            int32x4_t yvh = vmlal_n_s16(vdupq_n_s32(128), vget_high_s16(y16), 298);
            uint8x8x4_t px;
            px.val[0] = vqmovun_s16(vcombine_s16(vshrn_n_s32(vaddq_s32(yvl, crl), 8), vshrn_n_s32(vaddq_s32(yvh, crh), 8)));
            px.val[1] = vqmovun_s16(vcombine_s16(vshrn_n_s32(vaddq_s32(yvl, cgl), 8), vshrn_n_s32(vaddq_s32(yvh, cgh), 8)));
            px.val[2] = vqmovun_s16(vcombine_s16(vshrn_n_s32(vaddq_s32(yvl, cbl), 8), vshrn_n_s32(vaddq_s32(yvh, cbh), 8)));
            px.val[3] = a;
            vst4_u8((uint8_t *)((r ? d1 : d0) + 8 * half), px);
        }
    }
}
#endif
static void to_rgb32_mb(const mpeg2_info_t *info, uint8_t *dst, uint32_t mbs)
{
    const mpeg2_sequence_t *s = info->sequence;
    const mpeg2_fbuf_t *f = info->display_fbuf;
    unsigned w = s->width, h = s->height, cw = s->chroma_width;
    unsigned mbw = (w + 15) / 16, mbh = (h + 15) / 16;
    if (mbs > mbw * mbh) mbs = mbw * mbh;
    if (!dst) return;
    csc_init();
    const uint8_t *Y = f->buf[0], *U = f->buf[1], *V = f->buf[2];
    for (unsigned m = 0; m < mbs; m++) {
        unsigned x0 = (m / mbh) * 16, y0 = (m % mbh) * 16;      /* column-major */
        uint32_t *d = (uint32_t *)(dst + m * 1024u);
        if (x0 + 16 <= w && y0 + 16 <= h && !((uintptr_t)d & 3)) {   /* a whole macroblock */
            for (unsigned y = 0; y < 16; y += 2, d += 32) {
                const uint8_t *y0l = Y + (y0 + y) * w + x0, *y1l = y0l + w;
                const uint8_t *ul = U + ((y0 + y) >> 1) * cw + (x0 >> 1), *vl = V + ((y0 + y) >> 1) * cw + (x0 >> 1);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
                csc_rows_neon(d, d + 16, y0l, y1l, ul, vl, 0x80);
                continue;
#endif
                for (unsigned x = 0; x < 16; x += 2) {
                    int u = ul[x >> 1], v = vl[x >> 1];
                    int cr = t_rv[v], cg = t_gu[u] + t_gv[v], cb = t_bu[u];
                    d[x] = csc_px(t_y[y0l[x]], cr, cg, cb);
                    d[x + 1] = csc_px(t_y[y0l[x + 1]], cr, cg, cb);
                    d[16 + x] = csc_px(t_y[y1l[x]], cr, cg, cb);
                    d[16 + x + 1] = csc_px(t_y[y1l[x + 1]], cr, cg, cb);
                }
            }
            continue;
        }
        uint8_t *db = (uint8_t *)d;                                /* an edge macroblock: clamp to the picture */
        for (unsigned y = 0; y < 16; y++) {
            unsigned yy = y0 + y < h ? y0 + y : h - 1;
            const uint8_t *yl = Y + yy * w, *ul = U + (yy >> 1) * cw, *vl = V + (yy >> 1) * cw;
            for (unsigned x = 0; x < 16; x++, db += 4) {
                unsigned xx = x0 + x < w ? x0 + x : w - 1;
                uint32_t p = csc_px(t_y[yl[xx]], t_rv[vl[xx >> 1]], t_gu[ul[xx >> 1]] + t_gv[vl[xx >> 1]], t_bu[ul[xx >> 1]]);
                memcpy(db, &p, 4);
            }
        }
    }
}

/* MEGAMIX-MOVIETEX: the same colours as plain rows (alpha 1.0): two rows at a time, 16 pixels a step */
static void to_rgba_rows(const mpeg2_info_t *info, uint32_t *px, uint32_t stride)
{
    const mpeg2_sequence_t *s = info->sequence;
    const mpeg2_fbuf_t *f = info->display_fbuf;
    unsigned w = s->width, h = s->height, cw = s->chroma_width;
    csc_init();
    for (unsigned y = 0; y + 1 < h; y += 2) {
        const uint8_t *y0 = f->buf[0] + y * w, *y1 = y0 + w, *u = f->buf[1] + (y >> 1) * cw, *v = f->buf[2] + (y >> 1) * cw;
        uint32_t *d0 = px + y * stride, *d1 = d0 + stride;
        unsigned x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        for (; x + 16 <= w; x += 16) {
            __builtin_prefetch(y0 + x + 64); __builtin_prefetch(y1 + x + 64);
            csc_rows_neon(d0 + x, d1 + x, y0 + x, y1 + x, u + (x >> 1), v + (x >> 1), 0xFF);
        }
#endif
        for (; x < w; x++) {
            int cr = t_rv[v[x >> 1]], cg = t_gu[u[x >> 1]] + t_gv[v[x >> 1]], cb = t_bu[u[x >> 1]];
            d0[x] = csc_px(t_y[y0[x]], cr, cg, cb) | 0xFF000000u;
            d1[x] = csc_px(t_y[y1[x]], cr, cg, cb) | 0xFF000000u;
        }
    }
}

static void fail_log(int why, uint32_t mp, int st)
{
    static const char *const nm[] = {"movies off", "after the end", "movie object stopping (+168 = 1)", "no data 10 s",
                                     "out of memory", "decoder end", "no progress"};
    static unsigned said[8];
    if (why < 7 && said[why]++ < 4)
        LOG("pack: MEGAMIX-BGA: sceMpegGetPicture -> -1: %s (mpeg %08x, state %d, %d pictures, fifo %u, ended %d)\n",
            nm[why], mp, st, pictures, fifo.n, ended);
}
#define FAIL(why, st) do { fail_log(why, mp, st); RET(-1); return; } while (0)

/* sceMpegGetPicture(mp, rgb32, mb count) -> 0, or < 0 (no picture: the stream stopped or broke) */
static void mmx_mpeg_get_picture_body(R5900Ctx *c);
static int async_ready(void);
static void mmx_mpeg_get_picture_async(R5900Ctx *c);
HLE_FN(mmx_mpeg_get_picture)
{
    /* the whole call, for the log: real time per picture asked, of it the game's callback, and vblank waits */
    uint64_t t = hle_plat_pace_now_us();
    if (async_ready()) mmx_mpeg_get_picture_async(c);
    else mmx_mpeg_get_picture_body(c);
    call_us += hle_plat_pace_now_us() - t;
    if (++call_n % 300 == 0) {
        LOG("pack: MEGAMIX-BGA: per call over 300 calls: %.2f ms in sceMpegGetPicture (the game's data callback %.2f ms), "
            "%.1f vblank waits; waiting for the decoder %.2f ms (the game goes on)\n", call_us / 300000.0, cb_us / 300000.0,
            wait_n / 300.0, late_n / 300.0);
        call_us = cb_us = wait_n = late_n = 0;
    }
}
static void mmx_mpeg_get_picture_body(R5900Ctx *c)
{
    uint32_t mp = ARG(0), out = ARG(1), mbs = ARG(2);
    if (!movies_on()) FAIL(0, -1);
    if (!dec) {
        dec = mpeg2_init();
        if (!dec) { LOG("pack: MEGAMIX-BGA: mpeg2_init failed\n"); RET(-1); return; }
    }
    if (mp != cur_mp) stream_reset(mp, "new stream");
    const mpeg2_info_t *info = mpeg2_info(dec);
    uint64_t t0 = hle_plat_pace_now_us();
    int trace[16], ntrace = 0, stuck = 0;
    for (int guard = 0; guard < 100000; guard++) {
        mpeg2_state_t st = mpeg2_parse(dec);
        if (ntrace < 16) trace[ntrace++] = (int)st;
        if (st == STATE_BUFFER || st == STATE_SLICE || st == STATE_END) stuck = 0;
        else if (++stuck == 2000) {
            /* the decoder goes round without asking for data: log what it says, start a fresh one */
            static int said;
            if (said++ < 4) {
                char t[96]; int o = 0;
                for (int k = 0; k < ntrace && o < 90; k++) o += snprintf(t + o, sizeof t - o, "%d ", trace[k]);
                LOG("pack: MEGAMIX-BGA: decoder stuck (states %s; given %u bytes, fifo %u) - new decoder\n", t,
                    given.n, fifo.n);
            }
            mpeg2_close(dec);
            dec = mpeg2_init();
            if (!dec) FAIL(4, st);
            info = mpeg2_info(dec);
            stuck = 0;
            continue;
        }
        switch (st) {
        case STATE_BUFFER: {
            /* everything given before is consumed: take what the game sends next */
            if (ended) FAIL(1, st);
            /* the game's no-data callback chains the packets it has to the IPU; when its reader has none yet, this
               thread waits for the next vblank (guest time goes on, the reader and the disc get their turn) -
               spinning here would stop the guest clock and the data would never come */
            int waits = 0;
            for (;;) {
                if (gw(mp + 168) == 1) FAIL(2, st);                  /* the movie object is being stopped */
                c->r[4].d[0] = (uint64_t)(int64_t)(int32_t)mp;
                { uint64_t tb = hle_plat_pace_now_us(); fn_00109a78(c); cb_us += hle_plat_pace_now_us() - tb; }
                cb_calls++;
                if (fifo.n) break;
                /* 0 from the callback: the game's video input is not open yet (its reader thread opens it once
                   the stream starts) - wait like for an empty ring */
                if (++waits > 600) {                                   /* 10 s without data */
                    errors++;
                    LOG("pack: MEGAMIX-BGA: no video data for 10 s (mpeg %08x, %d pictures; IPU transfers %llu, "
                        "%llu bytes; callbacks %llu, the last returned %u)\n", mp, pictures,
                        (unsigned long long)ipu_xfers, (unsigned long long)ipu_bytes, (unsigned long long)cb_calls,
                        (uint32_t)c->r[2].d[0]);
                    FAIL(3, st);
                }
                wait_n++;
                hle_wait_vsync();
            }
            if (waits > maxwait) maxwait = waits;
            /* libmpeg2 keeps pointers into what it was given: a copy (the FIFO grows whenever the game sends) */
            t0 = hle_plat_pace_now_us();                              /* the wait above is not decoding */
            if (!buf_room(&given.b, &given.cap, fifo.n)) { errors++; FAIL(4, st); }
            memcpy(given.b, fifo.b, fifo.n);
            given.n = fifo.n;
            fifo.n = 0;
            fed += given.n;
            mpeg2_buffer(dec, given.b, given.b + given.n);
            break;
        }
        case STATE_SLICE:
        case STATE_END:
        case STATE_INVALID_END:
            if (st != STATE_SLICE) ended = 1;
            if (info->display_fbuf && info->sequence) {
                { uint64_t tc = hle_plat_pace_now_us(); to_rgb32_mb(info, (uint8_t *)gptr(out, mbs * 1024u), mbs); csc_us += hle_plat_pace_now_us() - tc; }
                /* sceMpeg { int width, height, frameCount; ... }: the game draws the BGA with mp->width / height */
                uint32_t *m = (uint32_t *)gptr(mp, 12);
                m[0] = info->sequence->width;
                m[1] = info->sequence->height;
                m[2] = (uint32_t)pictures + 1;
                if (hle_verbose && pictures < 8)
                    LOG("pack: MEGAMIX-BGA: picture %d -> %08x (%u MBs)\n", pictures, out, mbs);
                if (!pictures++)
                    LOG("pack: MEGAMIX-BGA: first picture %ux%u (mpeg %08x, %u MBs asked, vtime %.2f s)\n",
                        info->sequence->width, info->sequence->height, mp, mbs, (double)hle_vtime / EE_HZ);
                dec_us += hle_plat_pace_now_us() - t0;
                if (++dec_n % 300 == 0) {
                    LOG("pack: MEGAMIX-BGA: %llu pictures, %.2f ms each (decode + RGB, of it RGB %.2f ms) over the last 300\n",
                        (unsigned long long)dec_n, dec_us / 300000.0, csc_us / 300000.0);
                    dec_us = csc_us = 0;
                }
                RET(0);
                return;
            }
            if (ended) FAIL(5, st);
            break;
        case STATE_INVALID:
            errors++;
            break;
        default:
            break;
        }
    }
    errors++;
    FAIL(6, -1);
}

/* ================================================================== MEGAMIX-BGATHREAD
 * libmpeg2 + the colour conversion on a thread of their own (another core of the Vita): when sceMpegGetPicture
 * hands a picture to the game, it gives the decoder thread the data the game's callback has ready and lets it decode
 * the next picture while the game runs; the next call takes that picture (or waits for it). Only this thread calls
 * the game's code (the callback); the decoder thread touches libmpeg2, its own buffers and the input queue.
 * cfg bm_movie_thread=0: everything on the game's thread, as before. */
#ifdef HLE_VITA
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
typedef SceUID msem_t;
static int msem_init(msem_t *s, int v) { *s = sceKernelCreateSema("mmx_bga", 0, v, 0x7FFFFFFF, NULL); return *s >= 0; }
static void msem_wait(msem_t *s) { sceKernelWaitSema(*s, 1, NULL); }
static void msem_post(msem_t *s) { sceKernelSignalSema(*s, 1); }
static void w_loop(void);
static int w_entry(SceSize n, void *a) { (void)n; (void)a; w_loop(); return 0; }
static int worker_start(void)
{
    SceUID t = sceKernelCreateThread("mmx_bga_dec", w_entry, 0x10000100, 256 * 1024, 0, 0x40000, NULL);   /* user core 2 */
    if (t < 0) t = sceKernelCreateThread("mmx_bga_dec", w_entry, 0x10000100, 256 * 1024, 0, 0, NULL);
    return t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
}
#elif defined(HLE_PSP)
typedef int msem_t;
static int msem_init(msem_t *s, int v) { (void)s; (void)v; return 0; }
static void msem_wait(msem_t *s) { (void)s; }
static void msem_post(msem_t *s) { (void)s; }
static int worker_start(void) { return 0; }
#else
#include <pthread.h>
#include <semaphore.h>
typedef sem_t msem_t;
static int msem_init(msem_t *s, int v) { return sem_init(s, 0, (unsigned)v) == 0; }
static void msem_wait(msem_t *s) { while (sem_wait(s) != 0) {} }
static void msem_post(msem_t *s) { sem_post(s); }
static void w_loop(void);
static void *w_entry(void *a) { (void)a; w_loop(); return NULL; }
static int worker_start(void) { pthread_t t; return pthread_create(&t, NULL, w_entry, NULL) == 0; }
#endif

#ifdef HLE_VITA
static uint64_t w_now_us(void) { return (uint64_t)sceKernelGetProcessTimeWide(); }
#elif defined(HLE_PSP)
static uint64_t w_now_us(void) { return 0; }
#else
#include <time.h>
static uint64_t w_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
#endif
typedef struct WChunk { struct WChunk *next; uint32_t n; uint8_t data[]; } WChunk;
static WChunk *q_head, *q_tail, *w_cur;             /* the input queue; w_cur: what libmpeg2 reads now */
static uint32_t q_bytes;
static msem_t q_lock, job_sema, res_sema;
static int w_state = -1;                            /* -1 not tried, 0 off / failed, 1 running */
static int job_pending;
enum { R_PICTURE = 1, R_NEED_DATA, R_END, R_FAIL, R_SIZE };
static volatile int w_result, w_last, w_stuck;      /* w_last: the picture closes the stream (END) */
static uint8_t *w_rgb;
static uint32_t w_rgb_cap, w_mbs, w_w, w_h;
static volatile uint64_t w_dec_us, w_csc_us;
/* MEGAMIX-MOVIETEX: with the renderer's help (gsge_movie_alloc) a decoded picture is written into a GPU texture and
   the game's buffer stays as it is: hle_pack_movie_at tells the renderer which picture an upload from that buffer
   means. A 480x480 movie took 5 copies of 1 MB a picture on the game's thread. cfg bm_movie_direct=0: off. */
#define MPICS 24
static MoviePic mpic[MPICS];
static uint8_t mfree[MPICS + 1];            /* not shown any more, the oldest first */
static int nmpic, nmfree;
static int direct = -1, w_direct, w_pending, w_pst;
static MoviePic *w_pic;                     /* the worker's target (none: R_SIZE asks for one) */
static void movie_forget(void)              /* a new stream: the old buffers stand for nothing */
{
    for (int k = 0; k < nmpic; k++) if (mpic[k].out) { mpic[k].out = 0; mfree[nmfree++] = (uint8_t)k; }
}
const MoviePic *hle_pack_movie_at(uint32_t madr, uint32_t *off)
{
    madr &= 0x1FFFFFFu;
    for (int k = 0; k < nmpic; k++) {
        const MoviePic *p = &mpic[k];
        if (p->out && madr >= p->out && madr - p->out < ((p->w + 15) / 16) * p->mbh * 1024u) { *off = madr - p->out; return p; }
    }
    return NULL;
}
static MoviePic *movie_target(uint32_t w, uint32_t h)   /* a texture the GPU has finished with */
{
    const MoviePic *shown = gsge_movie_shown ? gsge_movie_shown() : NULL;
    MoviePic *p = NULL;
    if (nmfree >= 4 || nmpic == MPICS)
        for (int i = 0; i < nmfree && !p; i++)
            if (&mpic[mfree[i]] != shown) {
                p = &mpic[mfree[i]];
                memmove(mfree + i, mfree + i + 1, (size_t)(--nmfree - i));
            }
    if (!p && nmpic < MPICS) { p = &mpic[nmpic++]; memset(p, 0, sizeof *p); }
    if (!p) return NULL;
    if ((p->w != w || p->h != h || !p->px) && !gsge_movie_alloc(p, w, h)) {
        LOG("pack: MEGAMIX-BGA: no texture for a %ux%u movie - its pictures are copied\n", w, h);
        p->w = p->h = 0;
        p->px = NULL;
        mfree[nmfree++] = (uint8_t)(p - mpic);
        return NULL;
    }
    p->out = 0;
    p->mbh = (h + 15) / 16;
    return p;
}

static int w_run(void)
{
    const mpeg2_info_t *info = mpeg2_info(dec);
    int stuck = 0;
    for (int guard = 0; guard < 400000; guard++) {
        mpeg2_state_t st = w_pending ? (mpeg2_state_t)w_pst : mpeg2_parse(dec);
        w_pending = 0;
        if (st == STATE_BUFFER) {
            stuck = 0;
            msem_wait(&q_lock);
            WChunk *k = q_head;
            if (k) { q_head = k->next; if (!q_head) q_tail = NULL; q_bytes -= k->n; }
            msem_post(&q_lock);
            if (!k) return R_NEED_DATA;
            free(w_cur);
            w_cur = k;
            mpeg2_buffer(dec, k->data, k->data + k->n);
            continue;
        }
        if (st == STATE_SLICE || st == STATE_END || st == STATE_INVALID_END) {
            stuck = 0;
            if (info->display_fbuf && info->sequence) {
                uint32_t w = info->sequence->width, h = info->sequence->height, n = ((w + 15) / 16) * ((h + 15) / 16);
                w_mbs = n; w_w = w; w_h = h;
                w_last = st != STATE_SLICE;
                if (w_direct) {
                    if (!w_pic || w_pic->w != w || w_pic->h != h) { w_pending = 1; w_pst = (int)st; return R_SIZE; }
                    uint64_t tc = w_now_us();
                    to_rgba_rows(info, w_pic->px, w_pic->stride);
                    w_csc_us += w_now_us() - tc;
                    return R_PICTURE;
                }
                if (n * 1024u > w_rgb_cap) {
                    uint8_t *nb = realloc(w_rgb, n * 1024u);
                    if (!nb) return R_FAIL;
                    w_rgb = nb; w_rgb_cap = n * 1024u;
                }
                uint64_t tc = w_now_us();
                to_rgb32_mb(info, w_rgb, n);
                w_csc_us += w_now_us() - tc;
                return R_PICTURE;
            }
            if (st != STATE_SLICE) return R_END;
            continue;
        }
        if (++stuck == 2000) {                        /* going round without asking for data: a fresh decoder */
            w_stuck++;
            mpeg2_close(dec);
            dec = mpeg2_init();
            if (!dec) return R_FAIL;
            info = mpeg2_info(dec);
            stuck = 0;
        }
    }
    return R_FAIL;
}
static void w_loop(void)
{
    for (;;) {
        msem_wait(&job_sema);
        uint64_t t = w_now_us();
        int r = w_run();
        w_dec_us += w_now_us() - t;
        w_result = r;
        msem_post(&res_sema);
    }
}

/* wait for the decoder without stopping the game: its other threads run (steps of 1 ms) */
static int wait_result(void)              /* 0: the stream was reset meanwhile (its result is gone) */
{
#ifdef HLE_VITA
    while (sceKernelPollSema(res_sema, 1) < 0) {
        if (hle_in_intr) { msem_wait(&res_sema); break; }
        hle_alarm_add(hle_vtime + EE_HZ / 1000, 0, 0, 0, ALARM_THREAD_DELAY, hle_cur->id);
        hle_block(WK_DELAY, 0);
        late_n++;
        if (!job_pending) return 0;
    }
#else
    msem_wait(&res_sema);
#endif
    return 1;
}
static int async_ready(void)
{
    if (w_state < 0) {
        const char *v = hle_cfg_get("bm_movie_thread");
        w_state = 0;
        if (!(v && *v == '0') && msem_init(&q_lock, 1) && msem_init(&job_sema, 0) && msem_init(&res_sema, 0) &&
            worker_start())
            w_state = 1;
        LOG("pack: MEGAMIX-BGA: movie decoding %s (cfg bm_movie_thread=%s)\n",
            w_state ? "on a thread of its own (another core)" : "on the game's thread", v ? v : "1");
    }
    return w_state == 1;
}
static void async_idle(void)                         /* the decoder thread waits for a job; no input left */
{
    if (w_state != 1) return;
    if (job_pending) { msem_wait(&res_sema); job_pending = 0; }
    msem_wait(&q_lock);
    while (q_head) { WChunk *k = q_head; q_head = k->next; free(k); }
    q_tail = NULL; q_bytes = 0;
    msem_post(&q_lock);
    free(w_cur);
    w_cur = NULL;
    w_pending = 0;
    if (dec) mpeg2_buffer(dec, NULL, NULL);
}
static int q_push_fifo(void)                         /* what the callback delivered -> the decoder's queue */
{
    if (!fifo.n) return 0;
    WChunk *k = malloc(sizeof *k + fifo.n);
    if (!k) { errors++; fifo.n = 0; return 0; }
    k->next = NULL; k->n = fifo.n;
    memcpy(k->data, fifo.b, fifo.n);
    fed += fifo.n;
    fifo.n = 0;
    msem_wait(&q_lock);
    if (q_tail) q_tail->next = k; else q_head = k;
    q_tail = k;
    q_bytes += k->n;
    msem_post(&q_lock);
    return 1;
}
static void call_nodata_cb(R5900Ctx *c, uint32_t mp)
{
    c->r[4].d[0] = (uint64_t)(int64_t)(int32_t)mp;
    uint64_t tb = hle_plat_pace_now_us();
    fn_00109a78(c);
    cb_us += hle_plat_pace_now_us() - tb;
    cb_calls++;
}
static void mmx_mpeg_get_picture_async(R5900Ctx *c)
{
    uint32_t mp = ARG(0), out = ARG(1), mbs = ARG(2);
    if (!movies_on()) FAIL(0, -1);
    if (!dec) {
        dec = mpeg2_init();
        if (!dec) { LOG("pack: MEGAMIX-BGA: mpeg2_init failed\n"); RET(-1); return; }
    }
    if (mp != cur_mp) stream_reset(mp, "new stream");
    static int stuck_said;
    if (direct < 0) {
        const char *v = hle_cfg_get("bm_movie_direct");
        w_direct = direct = gsge_movie_alloc && !(v && *v == '0');
        LOG("pack: MEGAMIX-BGA: pictures %s (cfg bm_movie_direct)\n", direct ? "decoded into GPU textures" : "copied to the game");
    }
    for (;;) {
        if (ended && !job_pending) FAIL(1, 0);
        if (!job_pending) { msem_post(&job_sema); job_pending = 1; }
        if (!wait_result()) FAIL(2, 0);
        job_pending = 0;
        int r = w_result;
        if (r == R_SIZE) {                                  /* the first picture (of this size) waits for its texture */
            if (w_pic) mfree[nmfree++] = (uint8_t)(w_pic - mpic);
            w_pic = movie_target(w_w, w_h);
            if (!w_pic) w_direct = 0;
            continue;
        }
        if (w_stuck && stuck_said < 4) { stuck_said++; LOG("pack: MEGAMIX-BGA: decoder stuck %d time(s) - new decoder\n", w_stuck); }
        if (r == R_PICTURE) {
            uint32_t n = mbs < w_mbs ? mbs : w_mbs;
            if (w_direct && w_pic) {
                uint32_t a = out & 0x1FFFFFFu;
                for (int k = 0; k < nmpic; k++) if (mpic[k].out == a) { mpic[k].out = 0; mfree[nmfree++] = (uint8_t)k; }
                w_pic->out = a;
                w_pic = movie_target(w_w, w_h);             /* the next one's (NULL: R_SIZE asks again) */
            } else {
                uint8_t *dst = (uint8_t *)gptr(out, n * 1024u);
                if (dst) memcpy(dst, w_rgb, n * 1024u);
            }
            uint32_t *m = (uint32_t *)gptr(mp, 12);
            m[0] = w_w; m[1] = w_h; m[2] = (uint32_t)pictures + 1;
            if (!pictures++)
                LOG("pack: MEGAMIX-BGA: first picture %ux%u (mpeg %08x, %u MBs asked, vtime %.2f s)\n", w_w, w_h, mp, mbs,
                    (double)hle_vtime / EE_HZ);
            if (++dec_n % 300 == 0) {
                LOG("pack: MEGAMIX-BGA: %llu pictures, %.2f ms each on the decoder thread (of it RGB %.2f ms) over the last 300\n",
                    (unsigned long long)dec_n, w_dec_us / 300000.0, w_csc_us / 300000.0);
                w_dec_us = w_csc_us = 0;
            }
            if (w_last) ended = 1;
            else {
                /* the next picture is decoded while the game runs: the data the game has ready goes along */
                for (int k = 0; k < 8 && q_bytes < 256u * 1024u && gw(mp + 168) != 1; k++) {
                    call_nodata_cb(c, mp);
                    if (!q_push_fifo()) break;
                }
                msem_post(&job_sema);
                job_pending = 1;
            }
            RET(0);
            return;
        }
        if (r == R_NEED_DATA) {
            int waits = 0;
            for (;;) {
                if (gw(mp + 168) == 1) FAIL(2, 0);
                call_nodata_cb(c, mp);
                if (q_push_fifo()) break;
                if (++waits > 600) {
                    errors++;
                    LOG("pack: MEGAMIX-BGA: no video data for 10 s (mpeg %08x, %d pictures; IPU transfers %llu, "
                        "%llu bytes; callbacks %llu)\n", mp, pictures, (unsigned long long)ipu_xfers,
                        (unsigned long long)ipu_bytes, (unsigned long long)cb_calls);
                    FAIL(3, 0);
                }
                wait_n++;
                hle_wait_vsync();
            }
            if (waits > maxwait) maxwait = waits;
            continue;
        }
        if (r == R_END) { ended = 1; FAIL(5, 0); }
        errors++;
        FAIL(r == R_FAIL ? 4 : 6, 0);
    }
}

/* sceMpegIsEnd(mp) */
HLE_FN(mmx_mpeg_is_end)
{
    uint32_t mp = ARG(0);
    if (!movies_on()) {
        static uint32_t last;
        if (mp != last) { last = mp; LOG("pack: movie skipped (sceMpegIsEnd -> 1, mpeg %08x)\n", mp); }
        RET(1);
        return;
    }
    if (mp != cur_mp) stream_reset(mp, "new stream");
    RET(ended);
}

/* sceMpegReset(mp): a new stream for this decoder */
HLE_FN(mmx_mpeg_reset)
{
    uint32_t mp = ARG(0);
    fn_001098a8__guest(c);
    if (movies_on()) stream_reset(mp, "reset");
}

/* fn_00133d40(queue): the BGA's decoded-frame queue "empty" test - the original with the movies on, else BGA-SKIP */
HLE_FN(mmx_bga_queue_empty)
{
    if (movies_on()) { fn_00133d40__guest(c); return; }
    uint32_t q = ARG(0), n = gw(q + 12), mst = gw(0x00346980u + 168u);
    RET(n == 0 && mst == 3 ? 0 : n == 0);
}
