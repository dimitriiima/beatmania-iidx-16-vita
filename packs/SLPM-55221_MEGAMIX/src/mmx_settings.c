/* mmx_settings.c - MEGAMIX-SETTINGS: the options stay as the player left them.
 *
 *  1. launcher.cfg (what the MOD MENU saves). On the PS2 the MEGAMIX launcher copies it into the runtime at each boot;
 *     here the image is made once, so the copy is done at each boot by mmx_settings_boot().
 *  2. The game's own options (START in MUSIC SELECT: HI-SPEED, RANDOM, HARD, ...; the FREE commands and "plus" variants
 *     of the MOD MENU; the score graph and ghost). The game drops part of them when a mode is left, and all of them
 *     without a save on the memory card. They are kept here and in port_options.cfg (next to launcher.cfg), and put
 *     back after each function of the game that clears or loads them.
 *
 *  3. The profile is saved when the result of each FREE song is left (the launcher's "Autosave: after play"), as long as
 *     AUTOSAVE is ON in the game. mmx_save_auto() keeps the game's own saves at the other exits too.
 *
 * ps2rc.cfg: mmx_keep_options = 0 turns 2 off, mmx_save_each_song = 0 turns 3 off. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "hle_hostfs.h"
#include "hle_cfg.h"
#include "mmx_version.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "mmx_customize_settings.h"
#pragma GCC diagnostic pop

#define CONTROL   0x7f6df0u      /* vdisc.txt: settings 1 / customize 5 / skin / gsm / fast_slow */
#define CUSTOMIZE 0x7f6d84u
#define SKIN      0x7f6d20u
#define GAS_ON    0x7f73e4u
#define FAST_SLOW 0x7fab80u
#define SAVE_POLICY 0x7fafb0u    /* vdisc.txt: save 1; 1 = also after each FREE song */
#define PREFS_PTR 0x7945b8u      /* the game's option object: +4 4 play styles x 2 sides x 0x38, +1c4 the FREE commands */
#define GRAPH_PTR 0x7945e0u      /* +4 score graph, +5 ghost type, +6 ghost on */
#define MS_PTR    0x2ad328u      /* MUSIC SELECT state; +38 = 2: FREE */

void fn_00198230(R5900Ctx *c);                             /* MIRROR plus off */
void fn_001981b0(R5900Ctx *c);                             /* RANDOM plus off */
void fn_00198ba0__guest(R5900Ctx *c);
void fn_00198ee0__guest(R5900Ctx *c);
void fn_00154ed0__guest(R5900Ctx *c);
void fn_001783b0__guest(R5900Ctx *c);
void fn_00178650__guest(R5900Ctx *c);
void fn_007da318__guest(R5900Ctx *c);
void fn_007e2a70__guest(R5900Ctx *c);
void fn_007e0f38__guest(R5900Ctx *c);
void fn_007e2500__guest(R5900Ctx *c);

_Static_assert(sizeof(struct mm_control) == 260 && sizeof(struct cs_preferences) == 96, "MEGAMIX settings layout");

static void ww(uint32_t a, uint32_t v) { memcpy(hle_ram + a, &v, 4); }

/* ------------------------------------------------------------------ files */
static int rd(void *ctx, const char *path, void *out, unsigned cap)
{
    (void)ctx;
    uint32_t n = 0;
    int h = hle_hostfs_open(path, 1, &n);
    if (h < 0) return -2;                                  /* missing */
    if (n > cap) { hle_hostfs_close(h); return -1; }
    int64_t r = n ? hle_hostfs_read(h, 0, out, n) : 0;
    hle_hostfs_close(h);
    return r == (int64_t)n ? (int)n : -1;
}

const char *mmx_version(void) { return MMX_VERSION; }     /* MEGAMIX-MENUVER: the Vita menu shows it */

/* ------------------------------------------------------------------ 1. launcher.cfg */
void mmx_settings_boot(void)
{
    LOG("pack: MEGAMIX port version %s\n", MMX_VERSION);
    static struct mm_options o;
    static struct cs_preferences p;
    if (gw(CONTROL) != 1 || gw(CUSTOMIZE) != CS_VERSION) { LOG("settings: this image has another layout, launcher.cfg not applied\n"); return; }
    char path[80];
    memcpy(path, hle_ram + CONTROL + 180, sizeof path);
    path[sizeof path - 1] = 0;
    char *text = malloc(MM_CFG_MAX + 1);
    unsigned char *scratch = malloc(MM_CFG_MAX + MM_PENDING_HEADER + 1);
    const struct mm_cfg_io io = { 0, rd, 0 };
    int n = text && scratch ? mm_cfg_load(&io, path, text, scratch) : -1;
    mm_defaults(&o);
    cs_defaults(&p);
    if (n < 0 || mm_parse(&o, text, (unsigned)n) || cs_parse(&p, text, (unsigned)n))
        LOG("settings: %s not read (%d), the options of the image stay\n", path, n);
    else {
        cs_players(&p);
        mm_players(&o);
        memcpy(hle_ram + CONTROL + 4, &o, sizeof o);
        memcpy(hle_ram + CUSTOMIZE, &p, sizeof p);
        uint32_t t = (uint32_t)p.value[0][0] * 128 / 10;
        if (t > 255) t = 255;
        ww(SKIN + 0, t * 0x10101u);
        ww(SKIN + 4, (uint32_t)p.value[0][2] * 10);
        ww(SKIN + 16, (uint32_t)(256 * (10 - p.value[0][1]) / 10));
        ww(GAS_ON, mm_any_gas(&o));
        ww(FAST_SLOW, 1);
        LOG("settings: %s applied (%d bytes)\n", path, n);
    }
    free(text);
    free(scratch);
    const char *v = hle_cfg_get("mmx_save_each_song");
    ww(SAVE_POLICY, !v || atoi(v) != 0);
}

/* ------------------------------------------------------------------ 3. saving */
/* save_auto(): called once per frame until it returns non-zero. With the policy at 1 the mod drops every request that
 * does not follow a song, so a change made in CUSTOMIZE alone would be lost: here the policy only decides whether the
 * result screen saves. Unchanged data is still not written again. */
HLE_FN(mmx_save_auto)
{
    static uint64_t f0;
    static int active;
    uint32_t policy = gw(SAVE_POLICY);
    if (!active) { active = 1; f0 = hle_frame; }
    ww(SAVE_POLICY, 0);
    fn_007e2a70__guest(c);
    ww(SAVE_POLICY, policy);
    if ((uint32_t)c->r[2].d[0]) {
        active = 0;
        static int said;
        if (hle_frame - f0 > 2 && said++ < 40) LOG("save: profile check and save took %u frames\n", (unsigned)(hle_frame - f0));
    }
}

/* save_write(), save_load(): one memory card request or one look at its answer per frame, about 130 frames for a
 * profile. The card is a folder here and answers at once: several steps per frame, for at most about 5 ms of it. They draw nothing. */
static void steps(R5900Ctx *c, void (*fn)(R5900Ctx *))
{
    R5900Ctx in = *c;
    double t0 = hle_host_seconds();
    for (int i = 0; i < 64; i++) {
        if (i && hle_host_seconds() - t0 > 0.005) return;                /* MEGAMIX-FASTSAVE */
        if (i) *c = in;
        fn(c);
        if ((uint32_t)c->r[2].d[0]) return;
    }
}
HLE_FN(mmx_save_write) { steps(c, fn_007e0f38__guest); }
HLE_FN(mmx_save_load)  { steps(c, fn_007e2500__guest); }

/* ------------------------------------------------------------------ 2. the game's options */
#define NOPT (0x1c0 / 4)
typedef struct { uint32_t opt[NOPT]; uint8_t cmd[8], graph[4]; } Keep;   /* cmd: +1c4..1c9; graph: +4..6 */
static struct { char magic[8]; uint32_t sum; Keep k; } file;
static Keep keep, base;          /* what the player chose; what the game had after the last look */
static int have, based, free_part = 1, dirty, on = -1;
static uint64_t change_f;
#define OPTFILE "host:port_options.cfg"

static uint32_t sum(const Keep *k)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof *k; i++) h = (h ^ ((const uint8_t *)k)[i]) * 16777619u;
    return h;
}

static int ready(void)
{
    if (on < 0) {
        const char *v = hle_cfg_get("mmx_keep_options");
        on = !v || atoi(v) != 0;
        if (on && rd(0, OPTFILE, &file, sizeof file) == (int)sizeof file && !memcmp(file.magic, "MMXOPT1", 8) && file.sum == sum(&file.k)) {
            keep = file.k;
            have = 1;
            LOG("settings: the game options of the last session are kept\n");
        }
    }
    uint32_t p = gw(PREFS_PTR), g = gw(GRAPH_PTR);
    return on && p && p < HLE_RAM_SIZE - 0x1000 && g && g < HLE_RAM_SIZE - 0x1000;
}

static void look(Keep *k)
{
    const uint8_t *p = hle_ram + gw(PREFS_PTR);
    memset(k, 0, sizeof *k);
    memcpy(k->opt, p + 4, sizeof k->opt);
    memcpy(k->cmd, p + 0x1c4, 6);
    memcpy(k->graph, hle_ram + gw(GRAPH_PTR) + 4, 3);
}

/* what changed since the last look was chosen by the player */
static void capture(void)
{
    if (!ready() || !based) return;
    Keep now;
    look(&now);
    const uint8_t *p = hle_ram + gw(PREFS_PTR);
    for (int i = 8; i < NOPT; i += 14) if (p[0x1ca + (i / 14 & 1)]) now.opt[i] = base.opt[i];   /* 5KEYS forced by the controller */
    if (!memcmp(&now, &base, sizeof now)) return;
    for (int i = 0; i < NOPT; i++) if (now.opt[i] != base.opt[i]) keep.opt[i] = now.opt[i];
    if (memcmp(now.cmd, base.cmd, sizeof now.cmd)) memcpy(keep.cmd, now.cmd, sizeof keep.cmd);
    if (memcmp(now.graph, base.graph, sizeof now.graph)) memcpy(keep.graph, now.graph, sizeof keep.graph);
    base = now;
    have = dirty = 1;
    change_f = hle_frame;
}

static void rebase(void)
{
    look(&base);
    based = 1;
    if (!have) keep = base;
}

static void save(void)
{
    if (!dirty) return;
    dirty = 0;
    memcpy(file.magic, "MMXOPT1", 8);
    file.k = keep;
    file.sum = sum(&keep);
    int h = hle_hostfs_open(OPTFILE, 0x602, NULL);
    int bad = h < 0 || hle_hostfs_write(h, 0, &file, sizeof file) != (int64_t)sizeof file;
    if (h >= 0 && hle_hostfs_close(h) != 0) bad = 1;
    static int said;
    if (bad ? said++ < 4 : said < 1) { LOG(bad ? "settings: cannot write port_options.cfg\n" : "settings: port_options.cfg written\n"); said++; }
}

/* the commands and "plus" variants only exist in FREE: elsewhere the game's own functions take them off */
static void restore(R5900Ctx *c, int free_mode)
{
    if (!have) return;
    uint32_t a = gw(PREFS_PTR);
    uint8_t *p = hle_ram + a;
    uint32_t five[8];
    for (int i = 0; i < 8; i++) memcpy(&five[i], p + 4 + i * 0x38 + 0x20, 4);
    memcpy(p + 4, keep.opt, sizeof keep.opt);
    for (int i = 0; i < 8; i++) if (p[0x1ca + (i & 1)]) memcpy(p + 4 + i * 0x38 + 0x20, &five[i], 4);   /* 5KEYS forced by the controller */
    if (free_mode) memcpy(p + 0x1c4, keep.cmd, 6);
    else {
        memset(p + 0x1c4, 0, 6);
        R5900Ctx s = *c;
        s.r[4].d[0] = a;
        fn_00198230(&s);
        s = *c;
        s.r[4].d[0] = a;
        fn_001981b0(&s);
    }
    memcpy(hle_ram + gw(GRAPH_PTR) + 4, keep.graph, 3);
}

/* the functions of the game that clear or load the options: put them back at once (without the FREE part) */
static void around(R5900Ctx *c, void (*fn)(R5900Ctx *))
{
    capture();
    fn(c);
    free_part = 1;
    if (!ready()) return;
    save();
    restore(c, 0);
    rebase();
}
HLE_FN(mmx_opt_reset)   { around(c, fn_00198ba0__guest); }   /* all options off */
HLE_FN(mmx_opt_load)                                         /* from the memory card */
{
    LOG("settings: profile loaded from the memory card%s\n", ready() && have ? ", the kept options stay" : "");
    around(c, fn_00198ee0__guest);
}
HLE_FN(mmx_opt_leave)   { around(c, fn_00154ed0__guest); }   /* a mode is left: commands and variants off */
HLE_FN(mmx_graph_reset) { around(c, fn_001783b0__guest); }
HLE_FN(mmx_graph_load)  { around(c, fn_00178650__guest); }

/* MUSIC SELECT, once per frame (the MOD MENU's own hook) */
HLE_FN(mmx_select_update)
{
    static int seeded;
    if (!ready()) { fn_007da318__guest(c); return; }
    uint32_t ms = gw(MS_PTR);
    int free_mode = ms && gw(ms + 0x38) == 2;
    capture();                                             /* made since the last frame here (also during a song) */
    if (!based || (free_mode && free_part)) {
        restore(c, free_mode);
        rebase();
        if (free_mode) free_part = 0;
    }
    fn_007da318__guest(c);
    if (free_mode && !seeded) {                            /* the mod applies its copy of launcher.cfg once: older than ours */
        seeded = 1;
        if (have) { restore(c, 1); rebase(); }
    }
    capture();
    if (dirty && hle_frame - change_f > 30) save();
}
