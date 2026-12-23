/* mmx_lzss.c - MEGAMIX-LZSS2: the game's LZSS images unpacked faster and on three cores.
 *
 * A screen load unpacks 2..10 MB of images (MUSIC SELECT: 43 of them) with fn_001361e0(dst, src, len): 240 ms on the
 * Vita with the plain C version of the base pack. Here:
 *  - the decoder copies 8 bytes at a time where the match and the room allow it;
 *  - asset_unpack (the MEGAMIX runtime, 007df310) unpacks the palette and then image after image into one block that it
 *    does not look at until it is done: those images are queued, two worker threads and the game's thread take them,
 *    and the function returns when all are ready. Same bytes in RAM as one after the other.
 * ps2rc.cfg: bm_lzss_threads = 0 (all on the game's thread), bm_lzss = 0 (the base pack's switch: the original). */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "hle_cfg.h"
#include "hle_plat.h"

void fn_007df310__guest(R5900Ctx *c);
void hle_fn_bm_lzss(R5900Ctx *c);

typedef struct { uint64_t v; } __attribute__((packed, may_alias)) U64;
static inline void copy8(uint8_t *d, const uint8_t *s) { ((U64 *)d)->v = ((const U64 *)s)->v; }

/* LZSS, N 4096, F 18, threshold 2, ring start 4078. The output is the history; positions never written read as the
 * ring's initial state: 0 for 0..4077, hi[] (the uncleared stack of the original) for 4078..4095. The last match may
 * pass len by up to 17 bytes, as in the original: these go to over[], their number is returned. */
static uint32_t unpack(uint8_t *out, const uint8_t *in, uint32_t len, const uint8_t hi[18], uint8_t over[18])
{
    uint32_t di = 0;
    const uint32_t safe = len > 160 ? len - 160 : 0;       /* 8 items of at most 18 bytes + the 8-byte copies' excess */
    while (di < safe) {
        uint32_t flags = *in++;
        if (flags == 0xff) { copy8(out + di, in); di += 8; in += 8; continue; }
        for (int b = 0; b < 8; b++, flags >>= 1) {
            if (flags & 1) { out[di++] = *in++; continue; }
            uint32_t b0 = in[0], b1 = in[1];
            in += 2;
            uint32_t n = (b1 & 0xfu) + 3, dist = ((4078u + di) - (b0 | ((b1 & 0xf0u) << 4))) & 0xfffu;
            if (!dist) dist = 4096;
            uint8_t *q = out + di;
            if (dist > di) {                               /* reaches before the start */
                for (uint32_t k = 0; k < n; k++) {
                    int32_t j = (int32_t)(di + k) - (int32_t)dist;
                    uint32_t idx = (4078u + (uint32_t)j) & 0xfffu;
                    q[k] = j >= 0 ? out[j] : idx < 4078u ? 0 : hi[idx - 4078u];
                }
            } else if (dist >= 8) {
                const uint8_t *p = q - dist;
                copy8(q, p);
                if (n > 8) { copy8(q + 8, p + 8); if (n > 16) { q[16] = p[16]; q[17] = p[17]; } }
            } else if (dist == 1) {
                memset(q, q[-1], n);
            } else {
                const uint8_t *p = q - dist;
                for (uint32_t k = 0; k < n; k++) q[k] = p[k];
            }
            di += n;
        }
    }
    uint32_t flags = 0, no = 0;
    do {
        flags >>= 1;
        if (!(flags & 0x100)) flags = *in++ | 0xff00u;
        if (flags & 1) { out[di++] = *in++; continue; }
        uint32_t b0 = in[0], b1 = in[1];
        in += 2;
        uint32_t n = (b1 & 0xfu) + 3, dist = ((4078u + di) - (b0 | ((b1 & 0xf0u) << 4))) & 0xfffu;
        if (!dist) dist = 4096;
        for (uint32_t k = 0; k < n; k++, di++) {
            int32_t j = (int32_t)di - (int32_t)dist;
            uint32_t idx = (4078u + (uint32_t)j) & 0xfffu;
            uint8_t v = j >= (int32_t)len ? over[j - (int32_t)len] : j >= 0 ? out[j] : idx < 4078u ? 0 : hi[idx - 4078u];
            if (di < len) out[di] = v; else over[no++] = v;
        }
    } while (di < len);
    return no;
}

/* ------------------------------------------------------------------ the queue */
typedef struct { uint8_t *out; const uint8_t *in; uint32_t len, no; uint8_t hi[18], over[18]; } Job;
#define MAXJOB 64
static Job job[MAXJOB];
static int njob;                                           /* the game's thread only */
static int next_job, posted, done_jobs;                    /* atomic */

static int take(void)
{
    int i = __atomic_load_n(&next_job, __ATOMIC_ACQUIRE);
    while (i < __atomic_load_n(&posted, __ATOMIC_ACQUIRE))
        if (__atomic_compare_exchange_n(&next_job, &i, i + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            job[i].no = unpack(job[i].out, job[i].in, job[i].len, job[i].hi, job[i].over);
            return 1 + i;
        }
    return 0;
}

#ifdef HLE_VITA
#include <psp2/kernel/threadmgr.h>
static SceUID s_work, s_done;
#define POST(s) sceKernelSignalSema(s, 1)
#define WAIT(s) sceKernelWaitSema(s, 1, NULL)
#else
#include <pthread.h>
#include <semaphore.h>
static sem_t s_work_, s_done_;
#define s_work (&s_work_)
#define s_done (&s_done_)
#define POST(s) sem_post(s)
#define WAIT(s) while (sem_wait(s)) {}
#endif

static int want_done;                                      /* the game's thread sleeps on s_done: signalled only then */
static void worker(void)
{
    for (;;) {
        WAIT(s_work);
        while (take()) {
            __atomic_add_fetch(&done_jobs, 1, __ATOMIC_SEQ_CST);
            if (__atomic_exchange_n(&want_done, 0, __ATOMIC_SEQ_CST)) POST(s_done);
        }
    }
}
#ifdef HLE_VITA
static int w_entry(SceSize n, void *p) { (void)n; (void)p; worker(); return 0; }
static int start(void)
{
    s_work = sceKernelCreateSema("mmx_lz_work", 0, 0, 0x7FFFFFFF, NULL);
    s_done = sceKernelCreateSema("mmx_lz_done", 0, 0, 0x7FFFFFFF, NULL);
    if (s_work < 0 || s_done < 0) return 0;
    int n = 0;
    for (int i = 0; i < 2; i++) {                          /* user cores 1 and 2 */
        SceUID t = sceKernelCreateThread("mmx_lzss", w_entry, 0x10000100, 0x4000, 0, 0x20000 << i, NULL);
        if (t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0) n++;
    }
    return n;
}
#else
static void *w_entry(void *p) { (void)p; worker(); return NULL; }
static int start(void)
{
    sem_init(s_work, 0, 0); sem_init(s_done, 0, 0);
    int n = 0;
    for (int i = 0; i < 2; i++) { pthread_t t; if (!pthread_create(&t, NULL, w_entry, NULL)) { pthread_detach(t); n++; } }
    return n;
}
#endif

int hle_pack_loader(void);
void mmx_hitch_arm(void);                                  /* mmx_heavy.c: look at the next 3 seconds */
static int threads = -1, native = 1;
static void *group;                                        /* the guest thread inside asset_unpack */
static double g_ms, g_kb, w_ms, w_kb;
static unsigned g_images;

static void setup(void)
{
    const char *v = hle_cfg_get("bm_lzss"), *t = hle_cfg_get("bm_lzss_threads");
    native = !(v && *v == '0');
    threads = native && !(t && *t == '0') ? start() : 0;
    LOG("pack: MEGAMIX-LZSS2: images unpacked by %s, %d worker threads (cfg bm_lzss, bm_lzss_threads)\n",
        native ? "the fast decoder" : "the original", threads);
}

static void count(double ms, double kb)
{
    g_ms += ms; g_kb += kb; w_ms += ms; w_kb += kb;
    if (w_kb >= 2048) {
        LOG("pack: MEGAMIX-LZSS2: %.0f KB in %.1f ms (total %u images, %.0f KB, %.1f ms)\n", w_kb, w_ms, g_images, g_kb, g_ms);
        w_ms = w_kb = 0;
    }
}

/* MEGAMIX-LZSSWAIT: the game's loader thread does not unpack itself: it waits in virtual time for the two workers while the
 * main thread goes on drawing (a screen's images: 27..63 ms, the game stood still). cfg bm_lzss_wait=0: as before. */
static void loader_wait(void)
{
    static int on = -1;
    if (on < 0) { const char *v = hle_cfg_get("bm_lzss_wait"); on = !(v && *v == '0'); }
    if (!on || !hle_pack_loader() || hle_in_intr) return;
    while (__atomic_load_n(&done_jobs, __ATOMIC_SEQ_CST) < njob) {
        hle_alarm_add(hle_vtime + EE_HZ / 1000, 0, 0, 0, ALARM_THREAD_DELAY, hle_cur->id);
        hle_block(WK_DELAY, 0);
    }
}
static void finish(void)
{
    if (!njob || group != (void *)hle_cur) return;
    double t0 = hle_host_seconds(), kb = 0;
    loader_wait();
    while (take()) __atomic_add_fetch(&done_jobs, 1, __ATOMIC_ACQ_REL);
    for (;;) {
        __atomic_exchange_n(&want_done, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&done_jobs, __ATOMIC_SEQ_CST) >= njob) { __atomic_exchange_n(&want_done, 0, __ATOMIC_SEQ_CST); break; }
        WAIT(s_done);
    }
    for (int i = 0; i < njob; i++) {                       /* what a match wrote past an image, unless the next one lies there */
        Job *j = &job[i];
        kb += j->len / 1024.0;
        uint8_t *e = j->out + j->len;
        for (uint32_t k = 0; k < j->no; k++) {
            int covered = 0;
            for (int n = i + 1; n < njob; n++) if (e + k >= job[n].out && e + k < job[n].out + job[n].len) covered = 1;
            if (!covered) e[k] = j->over[k];
        }
    }
    njob = 0;
    __atomic_store_n(&posted, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&next_job, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&done_jobs, 0, __ATOMIC_RELEASE);
    count((hle_host_seconds() - t0) * 1e3, kb);
}

HLE_FN(mmx_lzss)
{
    if (threads < 0) setup();
    uint32_t dst = ARG(0), src = ARG(1), len = ARG(2), m = HLE_RAM_SIZE - 1, d0 = dst & m, s0 = src & m;
    if (!native || !len || (uint64_t)d0 + len + 32 > HLE_RAM_SIZE || (uint64_t)s0 + len + len / 8 + 64 > HLE_RAM_SIZE ||
        (s0 >= d0 && s0 < d0 + len + 32)) {                /* unpacked over its own input: byte by byte */
        finish();
        hle_fn_bm_lzss(c);
        return;
    }
    uint32_t ring = (uint32_t)c->r[29].d[0] - 4272u + 144u;
    int queue = threads > 0 && group && group == (void *)hle_cur && (uint32_t)c->r[31].d[0] == 0x7df464u && len >= 4096;
    if (queue && njob == MAXJOB) finish();
    g_images++;
    Job one, *j = queue ? &job[njob] : &one;
    j->out = hle_ram + d0;
    j->in = hle_ram + s0;
    j->len = len;
    for (int i = 0; i < 18; i++) j->hi[i] = hle_ram[(ring + 4078 + i) & m];
    if (queue) {
        njob++;
        __atomic_store_n(&posted, njob, __ATOMIC_RELEASE);
        POST(s_work);
        return;
    }
    double t0 = hle_host_seconds();
    j->no = unpack(j->out, j->in, len, j->hi, j->over);
    memcpy(j->out + len, j->over, j->no);
    count((hle_host_seconds() - t0) * 1e3, len / 1024.0);
}

HLE_FN(mmx_asset_unpack)
{
    mmx_hitch_arm();
    if (group) { fn_007df310__guest(c); return; }
    group = (void *)hle_cur;
    fn_007df310__guest(c);
    finish();
    group = NULL;
}

/* MEGAMIX-ASYNCREAD (hle_hostfs.c): the game's file loader (thread entry 0014cd10) reads while the main thread draws */
int hle_pack_loader(void) { return hle_cur && hle_cur->entry == 0x14cd10u; }
