/* mmx_heavy.c - MEGAMIX-HEAVYPROF: what the game does in a frame that draws very many sprites, for the log.
 *
 * Some songs start with one or two seconds of frames with 1,300 sprites (100 otherwise) that take 24 ms instead of 16.7.
 * When such frames come, a thread of its own looks every 0.4 ms at where the game is (the address its last call returns
 * to and its last loop, both kept by the translated code anyway), so the game itself does nothing more than before; the
 * sprites of one of the frames are listed too. At the end of the series the log has the places the time went to.
 * At most 1 series a session. cfg heavy_prof=0: off.
 * MEGAMIX-HITCHPROF: the same look once a millisecond in the 3 seconds after a screen's images begin to load (mmx_lzss.c):
 * a frame of 36 ms or more there gets a line with the places it was in. At most 60 lines. cfg hitch_prof=0: off. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hle.h"
#include "hle_cfg.h"

#define HEAVY_SPRITES 800u
#define N_KEY 1024
#define N_RUN 24
int mmx_heavy_list;                          /* gs_ge.c gives this frame's sprites to mmx_heavy_sprite */
volatile int mmx_in_gif;                     /* gs_ge.c: inside the drawing code */
static struct { uint32_t ra, where, gif, n; } key[N_KEY];
static volatile int run_, stopped_ = 1;
static uint32_t samples, lost, frames_n, frames_us, frames_gif, series;
static struct { uint32_t tbp, psm, tme, n; int x, y, w, h, u, v, dx, dy; uint32_t col; } rn[N_RUN];
static int nrn, listed;
static uint32_t runs_more;

static void look(void)
{
    const HleThread *t = hle_cur;
    if (!t) return;
    uint32_t ra = (uint32_t)t->c.r[31].d[0], w = hle_where, g = mmx_in_gif ? 1u : 0u;
    uint32_t h = (ra >> 2) * 2654435761u ^ (w >> 2) * 40503u ^ g;
    samples++;
    for (int i = 0; i < 16; i++) {
        uint32_t k = (h + (uint32_t)i) % N_KEY;
        if (!key[k].n) { key[k].ra = ra; key[k].where = w; key[k].gif = g; }
        if (key[k].ra == ra && key[k].where == w && key[k].gif == g) { key[k].n++; return; }
    }
    lost++;
}

#ifdef HLE_VITA
#include <psp2/kernel/threadmgr.h>
static SceUID wake;
static int looker(SceSize n, void *a)
{
    (void)n; (void)a;
    for (;;) {
        sceKernelWaitSema(wake, 1, NULL);
        while (run_) { look(); sceKernelDelayThread(400); }
        stopped_ = 1;
    }
    return 0;
}
static int start(void)
{
    wake = sceKernelCreateSema("mmx_heavy", 0, 0, 1, NULL);
    SceUID t = sceKernelCreateThread("mmx_heavy", looker, 0x10000100 - 20, 0x4000, 0, 0, NULL);
    return wake >= 0 && t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
}
static void go(void) { sceKernelSignalSema(wake, 1); }
#elif defined(HLE_PSP)
static int start(void) { return 0; }
static void go(void) {}
#else
#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
static sem_t wake;
static void *looker(void *a) { for (;;) { sem_wait(&wake); while (run_) { look(); usleep(400); } stopped_ = 1; } return a; }
static int start(void) { pthread_t t; sem_init(&wake, 0, 0); return pthread_create(&t, NULL, looker, NULL) == 0; }
static void go(void) { sem_post(&wake); }
#endif

void mmx_heavy_sprite(uint32_t tme, uint32_t tbp, uint32_t psm, float x0, float y0, float x1, float y1, float u, float v, uint32_t col)
{
    int x = (int)x0, y = (int)y0, w = (int)(x1 - x0), h = (int)(y1 - y0);
    if (nrn) {
        int i = nrn - 1;
        if (rn[i].tme == tme && rn[i].tbp == tbp && rn[i].psm == psm && rn[i].w == w && rn[i].h == h) {
            if (rn[i].n == 1) { rn[i].dx = x - rn[i].x; rn[i].dy = y - rn[i].y; }
            rn[i].n++;
            return;
        }
    }
    if (nrn == N_RUN) {                      /* full: the shortest run gives its place */
        int s = 0;
        for (int i = 1; i < nrn; i++) if (rn[i].n < rn[s].n) s = i;
        memmove(rn + s, rn + s + 1, (size_t)(nrn - s - 1) * sizeof rn[0]);
        nrn--;
        runs_more++;
    }
    rn[nrn].tme = tme; rn[nrn].tbp = tbp; rn[nrn].psm = psm; rn[nrn].n = 1; rn[nrn].col = col;
    rn[nrn].x = x; rn[nrn].y = y; rn[nrn].w = w; rn[nrn].h = h; rn[nrn].u = (int)u; rn[nrn].v = (int)v; rn[nrn].dx = rn[nrn].dy = 0;
    nrn++;
}

static void report(void)
{
    LOG("heavy: series %u: %u frames, %.1f ms each (drawing code %.1f ms); %u looks, %u not kept\n", series, frames_n,
        frames_us / 1000.0 / frames_n, frames_gif / 1000.0 / frames_n, samples, lost);
    for (int k = 0; k < 40 && samples; k++) {
        int b = -1;
        for (int i = 0; i < N_KEY; i++) if (key[i].n && (b < 0 || key[i].n > key[b].n)) b = i;
        if (b < 0 || key[b].n * 250 < samples) break;
        LOG("heavy: %5.1f%% %.2f ms  ra %08x loop %08x%s\n", key[b].n * 100.0 / samples,
            frames_us / 1000.0 / frames_n * key[b].n / samples, key[b].ra, key[b].where, key[b].gif ? " (drawing)" : "");
        key[b].n = 0;
    }
    for (int i = 0; i < nrn; i++)
        LOG("heavy: %4u sprites %s %04x psm %u: %dx%d first at %d,%d step %d,%d uv %d,%d colour %08x\n", rn[i].n,
            rn[i].tme ? "texture" : "plain", rn[i].tbp, rn[i].psm, rn[i].w, rn[i].h, rn[i].x, rn[i].y, rn[i].dx, rn[i].dy,
            rn[i].u, rn[i].v, rn[i].col);
    if (runs_more) LOG("heavy: and %u shorter runs of sprites\n", runs_more);
}

#ifndef HLE_PSP
#define N_HR 512
static struct { uint32_t ra, where; uint8_t gif, tid; } hr[N_HR];
static unsigned hr_n, hr_seen;               /* written by the looking thread / where the last frame ended */
static volatile int hr_on, hr_left, hr_asked;
static void hr_look(void)
{
    const HleThread *t = hle_cur;
    unsigned n = __atomic_load_n(&hr_n, __ATOMIC_RELAXED);
    if (t) { hr[n % N_HR].ra = (uint32_t)t->c.r[31].d[0]; hr[n % N_HR].where = hle_where; hr[n % N_HR].tid = (uint8_t)t->id; }
    else hr[n % N_HR].tid = 255;
    hr[n % N_HR].gif = mmx_in_gif != 0;
    __atomic_store_n(&hr_n, n + 1, __ATOMIC_RELEASE);
}
#ifdef HLE_VITA
static SceUID hr_wake;
static int hr_thread(SceSize n, void *a)
{
    (void)n; (void)a;
    for (;;) { sceKernelWaitSema(hr_wake, 1, NULL); while (hr_left > 0) { hr_look(); sceKernelDelayThread(1000); } hr_on = 0; }
    return 0;
}
static int hr_start(void)
{
    hr_wake = sceKernelCreateSema("mmx_hitch", 0, 0, 1, NULL);
    SceUID t = sceKernelCreateThread("mmx_hitch", hr_thread, 0x10000100 - 20, 0x4000, 0, 0, NULL);
    return hr_wake >= 0 && t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
}
static void hr_go(void) { sceKernelSignalSema(hr_wake, 1); }
#else
static sem_t hr_wake;
static void *hr_thread(void *a) { for (;;) { sem_wait(&hr_wake); while (hr_left > 0) { hr_look(); usleep(1000); } hr_on = 0; } return a; }
static int hr_start(void) { pthread_t t; sem_init(&hr_wake, 0, 0); return pthread_create(&t, NULL, hr_thread, NULL) == 0; }
static void hr_go(void) { sem_post(&hr_wake); }
#endif
void mmx_hitch_arm(void) { hr_asked = 1; }
static void hr_frame(uint32_t us)
{
    static int ready, said;
    if (ready < 0) return;
    unsigned n = __atomic_load_n(&hr_n, __ATOMIC_ACQUIRE);
    if (us >= 36000 && us < 1000000 && n > hr_seen && n - hr_seen < N_HR) {
        unsigned cnt = n - hr_seen, a = hr_seen;
        char line[400];
        int o = 0;
        uint8_t used[N_HR] = {0};
        for (int k = 0; k < 6; k++) {
            unsigned best = 0, bi = 0;
            for (unsigned i = 0; i < cnt; i++) {
                if (used[i]) continue;
                unsigned c = 0;
                for (unsigned j = i; j < cnt; j++) c += !used[j] && !memcmp(&hr[(a + i) % N_HR], &hr[(a + j) % N_HR], sizeof hr[0]);
                if (c > best) { best = c; bi = i; }
            }
            if (best < 2) break;
            unsigned x = (a + bi) % N_HR;
            for (unsigned j = 0; j < cnt; j++) if (!memcmp(&hr[(a + j) % N_HR], &hr[x], sizeof hr[0]) && j != bi) used[j] = 1;
            used[bi] = 1;
            o += snprintf(line + o, sizeof line - (size_t)o, " %u: thread %u ra %08x loop %08x%s;", best, hr[x].tid, hr[x].ra, hr[x].where, hr[x].gif ? " drawing" : "");
        }
        LOG("hitch: frame of %u.%u ms at iteration %llu, %u looks:%s\n", (unsigned)(us / 1000), (unsigned)(us / 100 % 10),
            (unsigned long long)hle_mainloop_iters, cnt, o ? line : " -");
        if (++said >= 60) { hr_left = 0; ready = -1; return; }
    }
    hr_seen = n;
    if (hr_left > 0) hr_left--;
    if (hr_asked) {
        hr_asked = 0;
        if (!ready) { const char *v = hle_cfg_get("hitch_prof"); ready = (v && *v == '0') || !hr_start() ? -1 : 1; if (ready < 0) return; }
        hr_left = 180;
        if (!hr_on) { hr_on = 1; hr_go(); }
    }
}
#else
void mmx_hitch_arm(void) {}
static void hr_frame(uint32_t us) { (void)us; }
#endif

/* once a frame, from the picture's end: the frame's time, its sprites, the time in the drawing code */
void mmx_heavy_frame(uint32_t us, uint32_t sprites, uint32_t gif_us)
{
    hr_frame(us);
    static int ready;                        /* 0 not tried, 1 yes, -1 off */
    if (ready < 0) return;
    mmx_heavy_list = 0;
    if (sprites >= HEAVY_SPRITES && us < 200000) {
        if (!ready) {
            const char *v = hle_cfg_get("heavy_prof");
            ready = (v && *v == '0') || !start() ? -1 : 1;
            if (ready < 0) return;
        }
        if (!run_) {                         /* the first of a series: looked at from the next one on */
            if (!stopped_) return;
            if (++series > 1) { ready = -1; return; }
            memset(key, 0, sizeof key);
            samples = lost = frames_n = frames_us = frames_gif = runs_more = 0;
            nrn = listed = 0;
            stopped_ = 0;
            run_ = 1;
            go();
            return;
        }
        frames_n++;
        frames_us += us;
        frames_gif += gif_us;
        if (frames_n == 4 && !listed) { listed = 1; mmx_heavy_list = 1; }
        return;
    }
    if (run_) {
        run_ = 0;
        if (frames_n) report();
    }
}
