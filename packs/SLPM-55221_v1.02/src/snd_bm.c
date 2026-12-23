/* snd_bm.c - SND-IOP (aplicar_som.py): the game's own IOP sound driver (SDDRVIOP.IRX "KCES SoundDriver Ver 0.1"),
 * translated to C on the player's PC by the PS2RC IOP recompiler (python -m ps2rc.iop gen ... --sym sddrv_irx ->
 * src/sddrv_gen.h, never distributed), run by the generic IOP runtime (ps2rc/iop/rt, copied here as iop_rt_c.h /
 * iop_rt_libs_c.h) with the SPU2 model (spu2_lite.c) behind libsd.
 *
 * What this glue adds:
 *   - the EE side: the game's RPC servers 0x05730573 (command batches) / 0x05730574 (single commands) are answered
 *     by the driver (sndbm_rpc, called from pack_main.c);
 *   - the IOP<->EE copies the driver does itself: sifman sceSifSetDma (the status block it sends to EE memory every
 *     tick: the song position the game's chart follows) / sceSifDmaStat, sifcmd sceSifGetOtherData (it pulls sample
 *     and stream data from EE memory), sceSifCheckStatRpc, sceSifRemoveRpc(Queue);
 *   - libsd AutoDMA (sceSdBlockTrans / sceSdBlockTransStatus / sceSdStopTrans / sceSdGetTransIntrHandlerArgument):
 *     the PCM input of the cores, played at 48 kHz from IOP memory, the half-buffer interrupts, the DMA position;
 *   - sceSdNote2Pitch (the runtime's answers a fixed 0x1000);
 *   - the clock: the IOP (alarms, delays), the SPU2 voices and the AutoDMA advance in 64-sample steps with the game's
 *     virtual time (hle_vtime), in lockstep;
 *   - the output (PSP): the 48 kHz mix into a ring, a sceAudio thread resamples it to 44.1 kHz.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "iop_rt_c.h"          /* = ps2rc/iop/rt/iop_rt.c */
#include "iop_rt_libs_c.h"     /* = ps2rc/iop/rt/iop_rt_libs.c */
#include "sddrv_gen.h"         /* the translated driver (generated on the player's PC) */
#include "spu2_lite.h"

/* ------------------------------------------------------------------ the host (HLE core) */
#ifndef SNDBM_TEST
void *gptr(uint32_t a, uint32_t n);
void hle_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
extern uint64_t hle_vtime;
const char *hle_cfg_get(const char *key);
#define SLOG(...) hle_logf(__VA_ARGS__)
#define SND_EE_HZ 294912000ull
#else
void *gptr(uint32_t a, uint32_t n);
extern uint64_t hle_vtime;
#define SLOG(...) printf(__VA_ARGS__)
#define SND_EE_HZ 294912000ull
static const char *hle_cfg_get(const char *k) { (void)k; return 0; }
#endif

#define SND_IOP_MEM  0x200000u
#define SND_STACK    (32u * 1024u)
#define SND_CHUNK    64u                         /* samples per lockstep step (1.33 ms) */

static IopRt *g_rt;
static int g_loaded, g_failed;
static Spu2 g_spu;
static Spu2Ops g_ops;
static uint8_t *g_spuram;
static uint64_t g_last_vtime, g_samples, g_us_done;
static int g_vt_init;
static int g_log_level = 1;                       /* cfg snd_log: 0 errors, 1 driver messages, 2 runtime, 3 calls */
static uint32_t g_diag_s = 5;                     /* cfg snd_diag: seconds between status lines (0 = off) */
static uint64_t g_diag_next = 5000000;
static int g_out = 1;                             /* cfg snd_out: 0 = silent (the driver still runs) */

static struct {
    uint64_t rpc[2], rpc_fail, setdma, setdma_bytes, getother, getother_bytes, adma_starts, adma_irqs, spu_irqs;
    uint64_t lagged_us;
    uint32_t last_status_ee, last_status_size;
} st;

/* EE address -> host pointer (kseg / uncached / uncached-accelerated views of RAM) */
static uint8_t *ee_ptr(uint32_t a, uint32_t n)
{
    uint32_t top = a >> 28;
    if (top == 0 || top == 1 || top == 2 || top == 3 || top == 8 || top == 9 || top == 0xA || top == 0xB)
        a &= 0x0FFFFFFFu;
    if (top == 1) a |= 0x10000000u;
    return (uint8_t *)gptr(a, n);
}

/* ------------------------------------------------------------------ coroutines and memory */
#if defined(HLE_PSP) || defined(HLE_VITA)
#include "hle_plat.h"
#ifdef HLE_PSP
#include <pspsysmem.h>
#include <pspthreadman.h>
#include <pspaudio.h>
#else                                                     /* SND-VITA: the same coroutines (hle_ctx_vita.S) */
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/audioout.h>
#endif
typedef struct { hle_hostctx ctx; void *stack; size_t size; } GCoro;
static GCoro g_main;
/* SND-CORO: a finished IOP thread's host stack is reused. The runtime asks for a new coroutine every time a thread
   (re)starts and has no "destroy": the driver's bank-load thread is started for every sample transfer, so each song
   took a new 32 KB host stack (out of the game thread's pool, then "in the hole"). A coroutine is free again when no
   IOP thread holds it as a live one (coro_started == 1). */
#define SND_MAXCORO 40
static GCoro *g_coros[SND_MAXCORO];
static int g_ncoro;
static int coro_in_use(const GCoro *g)
{
    if (!g_rt) return 0;
    for (int t = 0; t < IOP_MAX_THREADS; t++)
        if (g_rt->th[t].coro == g && g_rt->th[t].coro_started == 1) return 1;
    return 0;
}
static void *pc_create(void *u, size_t sz, void (*entry)(void))
{
    (void)u;
    for (int i = 0; i < g_ncoro; i++) {
        GCoro *g = g_coros[i];
        if (g->size >= sz && !coro_in_use(g)) { hle_plat_ctx_make(&g->ctx, g->stack, g->size, entry); return g; }
    }
    if (g_ncoro >= SND_MAXCORO) return 0;
    GCoro *g = (GCoro *)calloc(1, sizeof *g);
    void *s = hle_plat_stack_alloc(sz);
    if (!g || !s) { free(g); return 0; }
    g->stack = s;
    g->size = sz;
    hle_plat_ctx_make(&g->ctx, s, sz, entry);
    g_coros[g_ncoro++] = g;
    return g;
}
static void pc_swap(void *u, void *from, void *to) { (void)u; hle_plat_ctx_swap(&((GCoro *)from)->ctx, &((GCoro *)to)->ctx); }
static void *pc_main(void *u) { (void)u; return &g_main; }
static void coro_ops(IopCoroOps *o) { o->user = 0; o->create = pc_create; o->swap = pc_swap; o->main_ctx = pc_main; }
static void *big_alloc(void *u, size_t n)
{
    (void)u;
#ifdef HLE_PSP
    SceUID id = sceKernelAllocPartitionMemory(2, "ps2rc_snd", PSP_SMEM_Low, (SceSize)n, NULL);
    if (id < 0) return 0;
    void *p = sceKernelGetBlockHeadAddr(id);
    memset(p, 0, n);
    return p;
#else
    return calloc(1, n);
#endif
}
#else
#include <ucontext.h>                                     /* host tests: the same pooling over ucontext */
typedef struct { ucontext_t ctx; void *stack; size_t size; } GCoro;
static GCoro g_main;
#define SND_MAXCORO 40
static GCoro *g_coros[SND_MAXCORO];
static int g_ncoro;
static int coro_in_use(const GCoro *g)
{
    if (!g_rt) return 0;
    for (int t = 0; t < IOP_MAX_THREADS; t++)
        if (g_rt->th[t].coro == g && g_rt->th[t].coro_started == 1) return 1;
    return 0;
}
static void hc_make(GCoro *g, void (*entry)(void))
{
    getcontext(&g->ctx);
    g->ctx.uc_stack.ss_sp = g->stack;
    g->ctx.uc_stack.ss_size = g->size;
    g->ctx.uc_link = 0;
    makecontext(&g->ctx, entry, 0);
}
static void *pc_create(void *u, size_t sz, void (*entry)(void))
{
    (void)u;
    for (int i = 0; i < g_ncoro; i++) {
        GCoro *g = g_coros[i];
        if (g->size >= sz && !coro_in_use(g)) { hc_make(g, entry); return g; }
    }
    if (g_ncoro >= SND_MAXCORO) return 0;
    GCoro *g = (GCoro *)calloc(1, sizeof *g);
    g->stack = malloc(sz);
    g->size = sz;
    hc_make(g, entry);
    g_coros[g_ncoro++] = g;
    return g;
}
static void pc_swap(void *u, void *from, void *to) { (void)u; swapcontext(&((GCoro *)from)->ctx, &((GCoro *)to)->ctx); }
static void *pc_main(void *u) { (void)u; return &g_main; }
static void coro_ops(IopCoroOps *o) { o->user = 0; o->create = pc_create; o->swap = pc_swap; o->main_ctx = pc_main; }
int sndbm_test_ncoro(void) { return g_ncoro; }
static void *big_alloc(void *u, size_t n) { (void)u; return calloc(1, n); }
#endif

/* ------------------------------------------------------------------ log */
static void g_log(void *u, int level, const char *fmt, ...)
{
    (void)u;
    static int n0, n1;
    if (level > g_log_level) return;
    if (level == 0 && n0++ > 200) return;
    if (level >= 1 && n1++ > 2000) return;
    char b[800];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    size_t k = strlen(b);
    while (k && (b[k - 1] == '\n' || b[k - 1] == '\r')) b[--k] = 0;
    if (k) SLOG("snd%d: %s\n", level, b);
}

/* ------------------------------------------------------------------ sifman / sifcmd (the EE side of the IOP) */
static uint32_t g_dma_id;
static void b_SetDma(IopCpu *c)                   /* sceSifSetDma(SifDmaTransfer_t *, count): IOP -> EE */
{
    uint32_t t = iop_arg(c, 0), n = iop_arg(c, 1);
    for (uint32_t i = 0; i < n && i < 32; i++) {
        uint32_t d = t + 16u * i;
        uint32_t src = rd32(c->rt, d), dst = rd32(c->rt, d + 4), size = rd32(c->rt, d + 8);
        if (!size || size > 0x100000u) continue;
        uint8_t *e = ee_ptr(dst, size);
        if (e) memcpy(e, MEMP(c->rt, src), size);
        st.setdma++;
        st.setdma_bytes += size;
        st.last_status_ee = dst;
        st.last_status_size = size;
    }
    g_dma_id = (g_dma_id + 1) & 0xFFFF;
    if (!g_dma_id) g_dma_id = 1;
    iop_ret(c, g_dma_id);
}
static void b_DmaStat(IopCpu *c) { iop_ret(c, (uint32_t)-1); }   /* < 0: finished */
static void b_GetOtherData(IopCpu *c)            /* sceSifGetOtherData(rd, ee_src, iop_dst, size, mode): EE -> IOP */
{
    uint32_t src = iop_arg(c, 1), dst = iop_arg(c, 2), size = iop_arg(c, 3);
    if (size && size <= 0x200000u) {
        uint8_t *e = ee_ptr(src, size);
        uint32_t d = dst & IOP_MEM_MASK;
        if (d + size > c->rt->mem_size) size = c->rt->mem_size - d;
        if (e) memcpy(c->rt->mem + d, e, size);
        st.getother++;
        st.getother_bytes += size;
    }
    iop_ret(c, 0);
}
static void b_zero(IopCpu *c) { iop_ret(c, 0); }

/* ------------------------------------------------------------------ libsd AutoDMA (core PCM input) */
typedef struct {
    int active, loop;
    uint32_t base, size;                          /* IOP buffer */
    uint32_t pos;                                 /* bytes played (0..size), 4 bytes per stereo sample */
    uint32_t buff;                                /* the half being played (BlockTransBuff) */
} Adma;
static Adma g_adma[2];

static void adma_irq(int ch)
{
    IopRt *rt = g_rt;
    st.adma_irqs++;
    if (rt->sd.trans_func[ch])
        iop_rt_call_handler(rt, rt->sd.trans_func[ch], rt->sd.trans_gp[ch], (uint32_t)ch, rt->sd.trans_data[ch], 0);
}

static void b_BlockTrans(IopCpu *c)              /* sceSdBlockTrans(ch, mode, iop_addr, size, [start]) */
{
    int ch = (int)(iop_arg(c, 0) & 1u);
    uint32_t mode = iop_arg(c, 1), addr = iop_arg(c, 2), size = iop_arg(c, 3);
    Adma *a = &g_adma[ch];
    if ((mode & 3u) == 2u) {                     /* stop: the position */
        uint32_t r = (a->buff << 24) | ((a->base + a->pos) & 0xFFFFFFu);
        a->active = 0;
        iop_ret(c, r);
        return;
    }
    if ((mode & 3u) == 1u) { iop_ret(c, 0); return; }   /* read: not used */
    a->base = addr;
    a->size = size & ~3u;
    a->loop = (mode & 0x10u) != 0;
    a->pos = 0;
    a->buff = 0;
    a->active = a->size >= 8;
    st.adma_starts++;
    if (st.adma_starts <= 16)
        g_log(0, 2, "AutoDMA core %d start: 0x%05x + 0x%x %s\n", ch, addr, size, a->loop ? "loop" : "once");
    iop_ret(c, 0);
}

static void b_BlockTransStatus(IopCpu *c)        /* (buff << 24) | DMA address */
{
    Adma *a = &g_adma[iop_arg(c, 0) & 1u];
    iop_ret(c, (a->buff << 24) | ((a->base + a->pos) & 0xFFFFFFu));
}

static void b_StopTrans(IopCpu *c)
{
    g_adma[iop_arg(c, 0) & 1u].active = 0;
    iop_ret(c, 0);
}

static void b_GetTransIntrArg(IopCpu *c) { iop_ret(c, c->rt->sd.trans_data[iop_arg(c, 0) & 1u]); }

/* one stereo sample of core ch's AutoDMA (blocks of 256 L samples + 256 R samples), then advance */
static inline void adma_sample(int ch, int32_t *l, int32_t *r)
{
    Adma *a = &g_adma[ch];
    if (!a->active) return;
    uint32_t blk = a->pos & ~1023u, i = (a->pos & 1023u) >> 2;
    if (blk + 1024u <= a->size) {
        const uint8_t *p = g_rt->mem + ((a->base + blk) & IOP_MEM_MASK);
        *l += (int16_t)(p[i * 2] | p[i * 2 + 1] << 8);
        *r += (int16_t)(p[512 + i * 2] | p[512 + i * 2 + 1] << 8);
    }
    uint32_t half = a->size / 2u;
    a->pos += 4u;
    if (a->pos == half) { a->buff = 1; adma_irq(ch); }
    else if (a->pos >= a->size) {
        a->pos = 0;
        a->buff = 0;
        if (!a->loop) a->active = 0;
        adma_irq(ch);
    }
}

/* ------------------------------------------------------------------ libsd: note -> pitch */
static void b_Note2Pitch(IopCpu *c)              /* (center_note, center_fine, note, fine) -> 4096 = unity */
{
    int cn = (int)(iop_arg(c, 0) & 0xFFFF), cf = (int)(iop_arg(c, 1) & 0xFFFF);
    int n = (int)(iop_arg(c, 2) & 0xFFFF), f = (int)(int16_t)iop_arg(c, 3);
    double semis = (double)(n - cn) + (double)(f + cf) / 128.0;
    double p = 4096.0 * pow(2.0, semis / 12.0);
    if (p > 0x3FFF) p = 0x3FFF;
    if (p < 0) p = 0;
    iop_ret(c, (uint32_t)(p + 0.5));
}

/* ------------------------------------------------------------------ output (PSP) */
#ifdef HLE_PSP
static uint64_t real_us(void) { return (uint64_t)sceKernelGetSystemTimeWide(); }
static int g_clock_real = 1;
#elif defined(HLE_VITA)
static uint64_t real_us(void) { return (uint64_t)sceKernelGetProcessTimeWide(); }
static int g_clock_real = 1;
#else
#include <time.h>
static uint64_t real_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000u; }
static int g_clock_real = 0;                       /* host tests drive hle_vtime */
#endif
static uint64_t g_last_real;

#define RING_FRAMES 16384u                         /* 48 kHz stereo frames (~340 ms) */
#define OUT_TARGET 2400u                           /* ring fill aimed at: 50 ms of 48 kHz */
/* MEGAMIX-SNDLAT (Vita): during a song the ring is kept shorter, so a key is heard sooner. cfg snd_delay_ms = the
   fill in a song (default 25; 50 = as everywhere else). When the sound still runs dry 3 times in a song, 5 ms are
   added for the rest of the session. */
static volatile uint32_t g_target = OUT_TARGET;
static uint32_t g_song_target = 1200u;
static int g_sync = 1;                             /* MEGAMIX-SONGSYNC (cfg snd_sync) */
static int16_t g_ring[RING_FRAMES * 2];
static volatile uint32_t g_wr, g_rd;              /* frame counters (single producer / single consumer) */
static uint64_t g_underruns, g_overruns, g_cuts;

static uint32_t g_late;                            /* SND-LATE: frames still to drop (audio that is already late) */
static void ring_put(const int16_t *s, uint32_t n)
{
    if (!g_out) return;
    if (g_late) {                                  /* generated after a stall: its time has passed - not played */
        uint32_t k = g_late < n ? g_late : n;
        g_late -= k;
        s += k * 2;
        n -= k;
        if (!n) return;
    }
    uint32_t used = g_wr - g_rd;
    const uint32_t most = 3u * g_target;
    if (used + n > most) {                         /* SND-LATE: bursts never pile up latency */
        g_overruns++;
        if (used >= most) return;
        n = most - used;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (g_wr + i) % RING_FRAMES;
        g_ring[k * 2] = s[i * 2];
        g_ring[k * 2 + 1] = s[i * 2 + 1];
    }
    g_wr += n;
}

#if defined(HLE_PSP) || defined(HLE_VITA)
/* SND-LAT: the ring is kept near OUT_TARGET frames (~50 ms): the step from the 48 kHz ring to the output rate is
   nudged by up to 2 % with the fill level (the game's clock and the audio clock never match exactly), a ring 6x over
   the target is cut back at once (after a stall / at boot) - a rhythm game needs the sound close to the picture.
   base = (48000 << 16) / output rate. */
static void out_fill(int16_t *buf, int frames, int64_t base, uint32_t *frac_io, int *primed_io)
{
    uint32_t frac = *frac_io;
    const uint32_t target = g_target;
    uint32_t have = g_wr - g_rd;
    if (have > 6u * OUT_TARGET) { g_rd = g_wr - target; frac = 0; have = target; g_cuts++; }
    int64_t err = (int64_t)have - (int64_t)target, adj = base * err / ((int64_t)target * 50);
    if (adj > base / 50) adj = base / 50;
    if (adj < -base / 50) adj = -base / 50;
    uint32_t step = (uint32_t)(base + adj);
    uint32_t need = (uint32_t)(((uint64_t)frames * step + frac) >> 16) + 2u;
    if (!*primed_io && have < target) have = 0;
    if (have < need) {
        memset(buf, 0, (size_t)frames * 4u);
        if (*primed_io) {                          /* what is left, faded out: no click */
            g_underruns++;
            int left = have < (uint32_t)frames ? (int)have : frames;
            for (int i = 0; i < left; i++) {
                uint32_t a = (g_rd + (uint32_t)i) % RING_FRAMES;
                buf[i * 2] = (int16_t)(g_ring[a * 2] * (left - i) / left);
                buf[i * 2 + 1] = (int16_t)(g_ring[a * 2 + 1] * (left - i) / left);
            }
            g_rd += (uint32_t)left;
            frac = 0;
        }
        *primed_io = 0;
    } else {
        const int fresh = !*primed_io;
        *primed_io = 1;
        for (int i = 0; i < frames; i++) {
            uint32_t k = frac >> 16, w = frac & 0xFFFF;
            uint32_t a = (g_rd + k) % RING_FRAMES, b = (g_rd + k + 1) % RING_FRAMES;
            buf[i * 2] = (int16_t)((g_ring[a * 2] * (int32_t)(65536 - w) + g_ring[b * 2] * (int32_t)w) >> 16);
            buf[i * 2 + 1] = (int16_t)((g_ring[a * 2 + 1] * (int32_t)(65536 - w) + g_ring[b * 2 + 1] * (int32_t)w) >> 16);
            frac += step;
        }
        if (fresh)                                 /* starts again: faded in */
            for (int i = 0; i < 64 && i < frames; i++) {
                buf[i * 2] = (int16_t)(buf[i * 2] * i / 64);
                buf[i * 2 + 1] = (int16_t)(buf[i * 2 + 1] * i / 64);
            }
        g_rd += frac >> 16;
        frac &= 0xFFFF;
    }
    *frac_io = frac;
}
#endif

#ifdef HLE_PSP
#define OUT_FRAMES 512                             /* 11.6 ms blocks at 44.1 kHz */
static int out_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    static int16_t buf[OUT_FRAMES * 2] __attribute__((aligned(64)));
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, OUT_FRAMES, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0) { SLOG("snd: no sceAudio channel (%08x) - silent\n", (unsigned)ch); return 0; }
    uint32_t frac = 0;
    int primed = 0;
    const int64_t base = (int64_t)((48000ull << 16) / 44100u);
    for (;;) {
        out_fill(buf, OUT_FRAMES, base, &frac, &primed);
        sceAudioOutputPannedBlocking(ch, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, buf);
    }
    return 0;
}
static void out_start(void)
{
    if (!g_out) return;
    SceUID t = sceKernelCreateThread("ps2rc_snd_out", out_thread, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
    else SLOG("snd: output thread not created (%08x) - silent\n", (unsigned)t);
}
#elif defined(HLE_VITA)
#define OUT_FRAMES 512                             /* largest block */
static int out_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    static int16_t buf[OUT_FRAMES * 2] __attribute__((aligned(64)));
    int block = 256;                               /* 5.3 ms at 48 kHz (the Vita plays 48 kHz as is) */
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, block, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) {
        block = OUT_FRAMES;
        port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, block, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    }
    if (port < 0) { SLOG("snd: no sceAudioOut port (%08x) - silent\n", (unsigned)port); return 0; }
    int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    SLOG("snd: Vita output: sceAudioOut port %d, 48 kHz stereo, %d-frame blocks\n", port, block);
    uint32_t frac = 0;
    int primed = 0;
    for (;;) {
        out_fill(buf, block, (int64_t)1 << 16, &frac, &primed);
        sceAudioOutOutput(port, buf);
    }
    return 0;
}
static void out_start(void)
{
    if (!g_out) return;
    /* above the game thread (default priority): the sound never waits for the game */
    SceUID t = sceKernelCreateThread("ps2rc_snd_out", out_thread, 0x48, 0x4000, 0, 0, NULL);
    int r = t >= 0 ? sceKernelStartThread(t, 0, NULL) : t;
    if (r < 0) SLOG("snd: output thread not started (%08x) - silent\n", (unsigned)r);
}
#else
static void out_start(void) {}
#endif


/* ------------------------------------------------------------------ SND-DUMP: the 48 kHz mix to snd_dump.wav
   (cfg snd_dump=N: the first N seconds of sound after the driver starts, 0 = off; in the EBOOT folder). What the
   driver generates in game time - independent of the real-time output. The header is kept valid at every flush. */
#ifdef HLE_PSP
#include <pspiofilemgr.h>
const char *hle_plat_disc_root(void);
#endif
static uint32_t g_dump_max, g_dump_frames;          /* cfg snd_dump=N (off by default) */
static int g_dump_fd = -1;
#ifndef HLE_PSP
static FILE *g_dump_host;
#endif
static uint8_t *g_dump_buf;
static uint32_t g_dump_n;
#define DUMP_BUF (64u * 1024u)
static void dump_header(uint8_t *h, uint32_t frames)
{
    uint32_t data = frames * 4u, v;
    memcpy(h, "RIFF", 4); v = 36 + data; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4); uint16_t w = 1; memcpy(h + 20, &w, 2); w = 2; memcpy(h + 22, &w, 2);
    v = 48000; memcpy(h + 24, &v, 4); v = 48000 * 4; memcpy(h + 28, &v, 4); w = 4; memcpy(h + 32, &w, 2);
    w = 16; memcpy(h + 34, &w, 2); memcpy(h + 36, "data", 4); memcpy(h + 40, &data, 4);
}
static void dump_flush(void)
{
    if (g_dump_fd < 0 || !g_dump_n) return;
    uint8_t h[44];
    dump_header(h, g_dump_frames);
#ifdef HLE_PSP
    sceIoWrite(g_dump_fd, g_dump_buf, g_dump_n);
    sceIoLseek(g_dump_fd, 0, PSP_SEEK_SET);
    sceIoWrite(g_dump_fd, h, 44);
    sceIoLseek(g_dump_fd, 0, PSP_SEEK_END);
#else
    FILE *f = g_dump_host;
    fwrite(g_dump_buf, 1, g_dump_n, f); fseek(f, 0, SEEK_SET); fwrite(h, 1, 44, f); fseek(f, 0, SEEK_END);
#endif
    g_dump_n = 0;
}
static void dump_open(void)
{
    if (!g_dump_max) return;
    g_dump_buf = (uint8_t *)malloc(DUMP_BUF);
    if (!g_dump_buf) { g_dump_max = 0; return; }
#ifdef HLE_PSP
    char p[300];
    snprintf(p, sizeof p, "%s/snd_dump.wav", hle_plat_disc_root());
    g_dump_fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (g_dump_fd < 0) { SLOG("snd: snd_dump: cannot create %s (%08x)\n", p, (unsigned)g_dump_fd); g_dump_max = 0; return; }
    uint8_t h[44];
    dump_header(h, 0);
    sceIoWrite(g_dump_fd, h, 44);
    SLOG("snd: snd_dump: recording the first %u s of sound to %s\n", g_dump_max, p);
#else
#ifdef HLE_VITA
    {
        char p[300];
        snprintf(p, sizeof p, "%ssnd_dump.wav", hle_plat_disc_root());
        g_dump_host = fopen(p, "wb");
    }
#else
    g_dump_host = fopen("snd_dump.wav", "wb");
#endif
    if (!g_dump_host) { g_dump_max = 0; return; }
    uint8_t h[44];
    dump_header(h, 0);
    fwrite(h, 1, 44, g_dump_host);
    g_dump_fd = 0;
#endif
}
static void dump_put(const int16_t *s, uint32_t n)
{
    if (g_dump_fd < 0) return;
    if (g_dump_frames >= g_dump_max * 48000u) {
        dump_flush();
#ifdef HLE_PSP
        sceIoClose(g_dump_fd);
#else
        fclose(g_dump_host);
#endif
        g_dump_fd = -1;
        SLOG("snd: snd_dump: done (%u s)\n", g_dump_max);
        return;
    }
    if (g_dump_n + n * 4u > DUMP_BUF) dump_flush();
    memcpy(g_dump_buf + g_dump_n, s, n * 4u);
    g_dump_n += n * 4u;
    g_dump_frames += n;
}

/* ------------------------------------------------------------------ init */
void sndbm_init(void)
{
    if (g_rt || g_failed) return;
    const char *v;
    if ((v = hle_cfg_get("snd")) && *v == '0') { SLOG("snd: sound driver off (cfg snd=0)\n"); g_failed = 1; return; }
    if ((v = hle_cfg_get("snd_log")) && *v) g_log_level = atoi(v);
    if ((v = hle_cfg_get("snd_out")) && *v) g_out = atoi(v);
    if ((v = hle_cfg_get("snd_diag")) && *v) g_diag_s = (uint32_t)atoi(v);
    if ((v = hle_cfg_get("snd_dump")) && *v) g_dump_max = (uint32_t)atoi(v);
    if ((v = hle_cfg_get("snd_clock")) && *v) g_clock_real = atoi(v) != 0;
    if ((v = hle_cfg_get("snd_sync")) && *v) g_sync = atoi(v) != 0;
    if ((v = hle_cfg_get("snd_delay_ms")) && *v) {
        int ms = atoi(v);
        g_song_target = 48u * (uint32_t)(ms < 15 ? 15 : ms > 50 ? 50 : ms);
    }
    g_spuram = (uint8_t *)big_alloc(0, SPU2_RAM_SIZE);
    if (!g_spuram) { SLOG("snd: no memory for the SPU RAM - sound driver off\n"); g_failed = 1; return; }
    spu2_init(&g_spu, g_spuram);
    spu2_bind_ops(&g_spu, &g_ops, 0, 0, 0);

    IopRtConfig rc;
    memset(&rc, 0, sizeof rc);
    rc.mem_size = SND_IOP_MEM;
    rc.host_stack = SND_STACK;
    rc.alloc = big_alloc;
    coro_ops(&rc.coro);
    rc.sd.user = g_ops.user;
    rc.sd.ram = g_spuram;
    rc.sd.ram_size = SPU2_RAM_SIZE;
    rc.sd.set_param = g_ops.set_param;
    rc.sd.set_addr = g_ops.set_addr;
    rc.sd.get_envx = g_ops.get_envx;
    rc.sd.get_nax = g_ops.get_nax;
    rc.sd.key_on = g_ops.key_on;
    rc.sd.key_off = g_ops.key_off;
    rc.sd.set_irq = g_ops.set_irq;
    rc.sd.dma_begin = g_ops.dma_begin;
    rc.sd.dma_done = g_ops.dma_done;
    rc.log = g_log;
    g_rt = iop_rt_create(&rc);
    if (!g_rt) { SLOG("snd: IOP runtime not created (memory) - sound driver off\n"); g_failed = 1; return; }
    iop_rt_bind(g_rt, "sifman", 7, b_SetDma);
    iop_rt_bind(g_rt, "sifman", 8, b_DmaStat);
    iop_rt_bind(g_rt, "sifcmd", 18, b_zero);          /* sceSifCheckStatRpc: never busy (synchronous) */
    iop_rt_bind(g_rt, "sifcmd", 23, b_GetOtherData);
    iop_rt_bind(g_rt, "sifcmd", 24, b_zero);          /* sceSifRemoveRpc */
    iop_rt_bind(g_rt, "sifcmd", 25, b_zero);          /* sceSifRemoveRpcQueue */
    iop_rt_bind(g_rt, "thbase", 10, b_zero);          /* TerminateThread (module stop only) */
    iop_rt_bind(g_rt, "libsd", 13, b_Note2Pitch);
    iop_rt_bind(g_rt, "libsd", 18, b_BlockTrans);
    iop_rt_bind(g_rt, "libsd", 20, b_BlockTransStatus);
    iop_rt_bind(g_rt, "libsd", 28, b_GetTransIntrArg);
    iop_rt_bind(g_rt, "libsd", 30, b_StopTrans);
    static const char *const argv[] = {"SDDRVIOP.IRX"};
    int r = iop_rt_load(g_rt, &sddrv_irx, 1, argv, 8);
    const IopRtStats *s = iop_rt_stats(g_rt);
    SLOG("snd: sound driver %s (md5 %s, translated by ps2rc.iop) start -> %d; IOP threads %u, heap %u KB, "
         "unimplemented imports %u\n", sddrv_irx.name, sddrv_irx.md5, r, s->threads, s->mem_used >> 10,
         s->imports_unresolved);
    g_loaded = r >= 0;
    if (!g_loaded) { g_failed = 1; return; }
    out_start();
    dump_open();
}

/* ------------------------------------------------------------------ the clock */
static int16_t g_mix[SND_CHUNK * 2];

static void step(uint32_t n)
{
    /* IOP time to the end of this step */
    uint64_t s_end = g_samples + n;
    uint64_t us_end = s_end * 1000000ull / 48000u;
    iop_rt_advance_us(g_rt, us_end - g_us_done);
    g_us_done = us_end;
    iop_rt_run(g_rt);
    /* the voices, then the core inputs */
    spu2_render48(&g_spu, g_mix, n);
    if (g_adma[0].active || g_adma[1].active) {
        for (uint32_t i = 0; i < n; i++) {
            int32_t l = g_mix[i * 2], r = g_mix[i * 2 + 1];
            adma_sample(0, &l, &r);
            adma_sample(1, &l, &r);
            g_mix[i * 2] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            g_mix[i * 2 + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        }
    }
    if (spu2_irq_take(&g_spu)) { st.spu_irqs++; iop_rt_spu_irq(g_rt, 1); }
    iop_rt_run(g_rt);
    g_samples = s_end;
    ring_put(g_mix, n);
    dump_put(g_mix, n);
}

void sndbm_advance_us(uint64_t us)
{
    if (!g_loaded) return;
    uint64_t target = (g_us_done + us) * 48000ull / 1000000ull;
    while (g_samples < target) {
        uint64_t n = target - g_samples;
        step(n > SND_CHUNK ? SND_CHUNK : (uint32_t)n);
    }
}

/* diagnostics (SND-DIAG): every snd_diag seconds of IOP clock, one status line */
static void diag_line(void)
{
    char b[400];
    int n = 0;
    if (st.last_status_ee && st.last_status_size) {
        const uint8_t *p = ee_ptr(st.last_status_ee, st.last_status_size);
        for (uint32_t i = 0; i + 4 <= st.last_status_size && i < 68 && n < (int)sizeof b - 12; i += 4)
            n += snprintf(b + n, sizeof b - n, " %08x", (unsigned)(p[i] | p[i + 1] << 8 | p[i + 2] << 16 | (uint32_t)p[i + 3] << 24));
    }
    b[n] = 0;
    SLOG("snd: t=%.1f s (game %.1f s) rpc %llu/%llu dma %llu pull %llu (%llu KB) adma0 %s %05x+%x @%x adma1 %s %05x+%x @%x "
         "irqs %llu voices %u spuDMA %u KB out underruns %llu overruns %llu cuts %llu ring %u\n", (double)g_us_done / 1e6, (double)hle_vtime / SND_EE_HZ,
         (unsigned long long)st.rpc[0], (unsigned long long)st.rpc[1], (unsigned long long)st.setdma,
         (unsigned long long)st.getother, (unsigned long long)(st.getother_bytes >> 10),
         g_adma[0].active ? "on" : "off", g_adma[0].base, g_adma[0].size, g_adma[0].pos,
         g_adma[1].active ? "on" : "off", g_adma[1].base, g_adma[1].size, g_adma[1].pos,
         (unsigned long long)st.adma_irqs, spu2_sounding(&g_spu), iop_rt_stats(g_rt)->sd_dma_bytes >> 10,
         (unsigned long long)g_underruns, (unsigned long long)g_overruns, (unsigned long long)g_cuts, (unsigned)(g_wr - g_rd));
    SLOG("snd:   status[%08x]:%s\n", st.last_status_ee, b);
}

/* the commands the game sends: each new 0x0574 call (fno + arguments) and each new batch pattern (the command
   numbers of a 0x0573 batch) once - the arguments of its first occurrence are shown */
#define SEEN_MAX 192
static uint32_t g_seen[SEEN_MAX];
static int g_nseen;
static int seen(uint32_t h)
{
    for (int i = 0; i < g_nseen; i++) if (g_seen[i] == h) return 1;
    if (g_nseen < SEEN_MAX) g_seen[g_nseen++] = h;
    return 0;
}
static uint32_t fnv(const char *p) { uint32_t h = 2166136261u; while (*p) { h ^= (uint8_t)*p++; h *= 16777619u; } return h; }
static void log_cmds(uint32_t sid, uint32_t fno, const uint8_t *s, uint32_t ssize)
{
    static int nlines;
    if (nlines > 600 || !s) return;
    char b[300], sig[160];
    int n = 0, m = 0;
    #define W(o) ((uint32_t)(s[(o)] | s[(o) + 1] << 8 | s[(o) + 2] << 16 | (uint32_t)s[(o) + 3] << 24))
    if (sid == 0x05730574u) {
        n += snprintf(b + n, sizeof b - n, "0574 fno %u:", fno);
        for (uint32_t i = 0; i < ssize && i < 24; i += 4) n += snprintf(b + n, sizeof b - n, " %x", W(i));
        snprintf(sig, sizeof sig, "%s", b);
    } else {
        uint32_t tot = ssize >= 4 ? W(0) : 0, o = 4;
        n += snprintf(b + n, sizeof b - n, "0573 batch %u:", tot);
        m += snprintf(sig + m, sizeof sig - m, "B");
        if (tot > ssize) tot = ssize;
        while (o + 8 <= tot && n < (int)sizeof b - 40) {
            uint32_t cmd = W(o) & 0x7FFFFFFFu, len = W(o + 4);
            n += snprintf(b + n, sizeof b - n, " %u", cmd);
            if (m < (int)sizeof sig - 8) m += snprintf(sig + m, sizeof sig - m, " %u", cmd);
            if (len <= 24) { for (uint32_t k = 0; k < len; k += 4) n += snprintf(b + n, sizeof b - n, "%c%x", k ? ',' : '(', W(o + 8 + k)); if (len) n += snprintf(b + n, sizeof b - n, ")"); }
            else n += snprintf(b + n, sizeof b - n, "[%u]", len);
            if (len > tot) break;
            o += 8 + len;
        }
    }
    #undef W
    if (seen(fnv(sig))) return;
    nlines++;
    SLOG("snd: cmd %s (t=%.2f s, game %.2f s)\n", b, (double)g_us_done / 1e6, (double)hle_vtime / SND_EE_HZ);
}

/* MEGAMIX-SONGSYNC: in a song the game starts the music as one long stream and plays every other sound (keys, voices)
 * at its frame: nothing in the game takes back a difference in speed between the two. On the PS2 both follow real time,
 * 59.94 frames a second. Here the driver's clock lost a little time (0.15 %: after two minutes the music was 0.17 s
 * late), and every pause of the game put the music ahead for the rest of the song. So, from the first sound of the
 * stream to the end of the song, the driver's clock is held to the frames shown:
 *  - when the game stops for a moment the music waits for it;
 *  - what is still off is taken back slowly (0.5 % at most, not audible);
 *  - more than 80 ms off (many slow frames in a row): at once.
 * cfg snd_sync=0: as before. */
extern uint64_t hle_frame;
static int g_playing;
static uint64_t g_play_frame;
static struct { int on, n; uint64_t frame; double base, avg, worst, part; int64_t hold; uint32_t waits, jumps; } sy;
static int stream_plays(void)                      /* the place in the music stream is not 0 */
{
    uint32_t w[2] = {0, 0};
    const void *p = st.last_status_ee && st.last_status_size >= 8 ? ee_ptr(st.last_status_ee, 8) : 0;
    if (p) memcpy(w, p, 8);
    return (w[0] | w[1]) != 0;
}
static uint64_t song_us(uint64_t us, uint64_t dv)  /* us: real time since the last call, dv: the game's own time */
{
    if (!g_playing || !g_sync) { sy.on = 0; return us; }
    if (!sy.on) {
        if (!stream_plays()) return us;
        memset(&sy, 0, sizeof sy);
        sy.on = 1;
        SLOG("snd: the music starts %u frames after the song\n", (unsigned)(hle_frame - g_play_frame));
    }
    if (us > 40000 && us > dv + 30000) { us = dv; sy.waits++; }
    if (sy.hold > 0) {
        uint64_t k = (int64_t)us < sy.hold ? us : (uint64_t)sy.hold;
        sy.hold -= (int64_t)k;
        return us - k;
    }
    if (hle_frame != sy.frame) {                   /* once a frame, at the same place of it */
        sy.frame = hle_frame;
        double err = (double)hle_vtime * (1.001 * 1e6 / (double)SND_EE_HZ) - (double)(g_us_done + us);
        if (sy.n < 64) { sy.base += err / 64; sy.n++; return us; }   /* how the two stand when the music starts */
        double d = err - sy.base - sy.avg;
        sy.avg += d > 30000 || d < -30000 ? d / 4 : d / 32;      /* many slow frames: seen at once */
        double a = sy.avg < 0 ? -sy.avg : sy.avg;
        if (a > sy.worst) sy.worst = a;
    }
    if (sy.n < 64) return us;
    if (sy.avg < -80000) { sy.hold = (int64_t)-sy.avg; sy.avg = 0; sy.jumps++; return us; }
    if (sy.avg > 80000) {                          /* the missing part is made and not played */
        uint64_t k = (uint64_t)sy.avg;
        g_late += (uint32_t)(k * 48u / 1000u);
        sy.avg = 0;
        sy.jumps++;
        return us + k;
    }
    double rate = sy.avg / 4e6;
    if (rate > 0.005) rate = 0.005;
    if (rate < -0.005) rate = -0.005;
    double x = (double)us * (1 + rate) + sy.part;
    us = (uint64_t)x;
    sy.part = x - (double)us;
    return us;
}

/* SND-CLOCK: the IOP runs on the real clock, like on the PS2 (its own processor: when the EE is slow, the music does
   not slow down; when the EE catches up, it does not speed up). It stands still while the guest does (movie).
   cfg snd_clock=0: follow the game's virtual time (as before). */
#ifdef HLE_VITA
static void song_delay(void)                       /* MEGAMIX-SNDLAT */
{
    static int in;
    static uint64_t u0, start;
    static uint32_t low, had;
    uint32_t phase = 0;
    const void *at = ee_ptr(0x2ad534u, 4);         /* 3..4 READY, 5 playing, 6..7 the end */
    if (at) memcpy(&phase, at, 4);
    int song = phase >= 3 && phase <= 7;
    if (song != in) {
        in = song;
        g_target = song ? g_song_target : OUT_TARGET;
        if (!song && had)
            SLOG("snd: song over: delay kept at %u ms, lowest reserve %u ms, sound ran dry %u times\n",
                 (unsigned)(g_song_target / 48u), (unsigned)(low / 48u), (unsigned)(g_underruns - start));
        had = 0;
        if (!song && sy.on)
            SLOG("snd: music held to the frames: %.1f ms off at most, %u pauses of the game waited for, %u jumps (cfg snd_sync=%d)\n",
                 sy.worst / 1000, (unsigned)sy.waits, (unsigned)sy.jumps, g_sync);
    }
    if (!g_playing && song && phase >= 5) g_play_frame = hle_frame;
    g_playing = song && phase >= 5;
    if (phase != 5) return;
    if (!had) { had = 1; u0 = start = g_underruns; low = ~0u; }
    uint32_t have = g_wr - g_rd;
    if (have < low) low = have;
    if (g_underruns - u0 >= 3 && g_song_target < OUT_TARGET) {
        u0 = g_underruns;
        g_song_target = g_song_target + 240u > OUT_TARGET ? OUT_TARGET : g_song_target + 240u;
        g_target = g_song_target;
        SLOG("snd: the sound ran dry 3 times in this song: delay now %u ms\n", (unsigned)(g_song_target / 48u));
    }
}
#else
static void song_delay(void) {}
#endif
void sndbm_sync(void)
{
    if (!g_loaded) return;
    song_delay();
    uint64_t now = real_us();
    if (!g_vt_init) { g_vt_init = 1; g_last_vtime = hle_vtime; g_last_real = now; return; }
    if (hle_vtime <= g_last_vtime) {               /* the guest stands still: the IOP too (a short time is not lost) */
        if (now - g_last_real > 100000) g_last_real = now;
        return;
    }
    uint64_t us;
    if (g_clock_real) {
        us = now - g_last_real;
        if (us < 1000) return;
        g_last_real = now;
        us = song_us(us, (hle_vtime - g_last_vtime) * 1000000ull / SND_EE_HZ);
    } else {
        us = (hle_vtime - g_last_vtime) * 1000000ull / SND_EE_HZ;
        if (us < 1000) return;                     /* below a step: wait */
    }
    g_last_vtime = hle_vtime;
    if (us > 500000) { st.lagged_us += us - 500000; us = 500000; }
    if (us > 40000)                                /* SND-LATE: a stall (loading...): keep only the last 20 ms */
        g_late = (uint32_t)((us - 20000) * 48u / 1000u);
    sndbm_advance_us(us);
    if (g_diag_s && g_us_done >= g_diag_next) { g_diag_next = g_us_done + g_diag_s * 1000000ull; diag_line(); }
}

/* the game's RPC (EE addresses); 0 = answered */
int sndbm_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize)
{
    if (!g_rt && !g_failed) sndbm_init();          /* first call: from the game thread (its host stack pool) */
    if (!g_loaded) return -1;
    sndbm_sync();
    const void *s = send && ssize ? ee_ptr(send, ssize) : 0;
    void *r = recv && rsize ? ee_ptr(recv, rsize) : 0;
    st.rpc[sid & 1u ? 0 : 1]++;
    log_cmds(sid, fno, (const uint8_t *)s, ssize);
    int k = iop_rt_sif_call(g_rt, sid, fno, s, ssize, r, rsize);
    if (k != 0) {
        st.rpc_fail++;
        if (st.rpc_fail <= 16)
            SLOG("snd: RPC %08x fno %u (send %u bytes) not answered by the driver\n", sid, fno, ssize);
        if (r) memset(r, 0, rsize);
    }
    return 0;
}

void sndbm_report(void)
{
    if (!g_rt) { SLOG("snd: sound driver not running\n"); return; }
    const IopRtStats *s = iop_rt_stats(g_rt);
    SLOG("snd: RPC 0573 %llu / 0574 %llu (unanswered %llu); status DMA to EE %llu (%llu bytes, last %08x/%u); EE data "
         "pulled %llu (%llu bytes); AutoDMA starts %llu, half-buffer interrupts %llu; SPU IRQs %llu; voices peak %u\n",
         (unsigned long long)st.rpc[0], (unsigned long long)st.rpc[1], (unsigned long long)st.rpc_fail,
         (unsigned long long)st.setdma, (unsigned long long)st.setdma_bytes, st.last_status_ee, st.last_status_size,
         (unsigned long long)st.getother, (unsigned long long)st.getother_bytes, (unsigned long long)st.adma_starts,
         (unsigned long long)st.adma_irqs, (unsigned long long)st.spu_irqs, g_spu.peak_voices);
    SLOG("snd: IOP clock %.2f s, switches %u, interrupts %u, SPU DMA %u x / %u KB, heap peak %u KB, unimplemented "
         "calls %u; output underruns %llu, overruns %llu, lag dropped %.2f s\n", (double)g_us_done / 1e6, s->switches,
         s->intr_calls, s->sd_dmas, s->sd_dma_bytes >> 10, s->mem_peak >> 10, s->unimpl_calls,
         (unsigned long long)g_underruns, (unsigned long long)g_overruns, (double)st.lagged_us / 1e6);
}
