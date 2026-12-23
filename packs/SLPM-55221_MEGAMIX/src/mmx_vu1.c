/* mmx_vu1.c - MEGAMIX-VU1: VIF1 + a VU1 micro-mode interpreter for the menu backgrounds (MUSIC SELECT arcs, MODE SELECT
 * art...), which the game draws through VU1 (3 small microprograms). PS2RC has no VU1: the base pack skipped those
 * packets (VU1-SKIP). Here:
 *   - hle_pack_vif1_data (called by hle_mmio.c, MEGAMIX-VIF1TAP) gets the VIF1 DMA stream: VIF codes and their data
 *     (UNPACK into VU1 data memory with CL/WL, masks and STMOD; MPG into micro memory; BASE / OFFSET / ITOP double
 *     buffering; MSCAL / MSCALF / MSCNT run the program at once; DIRECT / DIRECTHL go to the GS as path 2);
 *   - the microprogram runs to its E bit; XGKICK sends the GIF packet from VU1 memory to the renderer
 *     (recorded, drawn by the game's thread as path 1). Results are taken as soon as an instruction issues (the VU interlocks on VF data);
 *     Q (DIV / SQRT / RSQRT) and the MAC / clip flags keep their latencies (7 / 13 and 4 cycles).
 *   - fn_00149400 (the packet builder) runs the original code again (cfg bm_vu1=0: the old skip).
 * Instruction encodings: the public VU instruction set documentation (as in ps2rc/vu/micro_gen_isa.py).
 */
#include <math.h>
#include <float.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "hle_cfg.h"
#include "hle_plat.h"
#include "mmx_vu1.h"
#include "gsge_mesh.h"
#include <stdio.h>

void hle_pack_gif_data(const uint8_t *qw, uint32_t nqw, uint32_t madr);
void fn_00149400__guest(R5900Ctx *c);

static int vu1_mode = -1;
static int native_off = -1;
static int getenv_native_off(void)
{
    if (native_off < 0) { const char *v = hle_cfg_get("bm_vu1_native"); native_off = v && *v == '0'; }
    return native_off;
}                 /* 1: VIF1 / VU1 modelled (default), 0: the packets skipped (old VU1-SKIP) */
static int vu1_on(void)
{
    if (vu1_mode < 0) {
        const char *v = hle_cfg_get("bm_vu1");
        vu1_mode = !(v && *v == '0');
        LOG("pack: MEGAMIX-VU1: menu VU1 packets %s (cfg bm_vu1=%d)\n", vu1_mode ? "built and run (VIF1 / VU1 model)" :
            "skipped", vu1_mode);
    }
    return vu1_mode;
}
/* MEGAMIX-VU1RATE: the programs run every N frames (the frames between draw the last result again):
   1 = every frame, 2 / 3 = every 2nd / 3rd frame, 0 = the backgrounds off (the old skip). The Vita menu's
   "Fundos dos menus" (vita_menu.cfg vu1_rate) decides; elsewhere cfg bm_vu1_rate (default 2). */
extern int vmenu_vu1_rate __attribute__((weak));
static int cfg_rate = -1;
static int vu1_rate(void)
{
    if (!vu1_on()) return 0;
    if (&vmenu_vu1_rate) return vmenu_vu1_rate >= 0 && vmenu_vu1_rate <= 3 ? vmenu_vu1_rate : 2;
    if (cfg_rate < 0) {
        const char *v = hle_cfg_get("bm_vu1_rate");
        cfg_rate = v ? atoi(v) : 2;
        if (cfg_rate < 0 || cfg_rate > 3) cfg_rate = 2;
        LOG("pack: MEGAMIX-VU1: programs run every %d frame(s) (cfg bm_vu1_rate)\n", cfg_rate);
    }
    return cfg_rate;
}

/* a real clock for both threads (hle_plat_pace_now_us shifts with the pacing) and messages of the worker thread
   (printed by the game's thread) */
#ifdef HLE_VITA
#include <psp2/kernel/processmgr.h>
static uint64_t now_us(void) { return (uint64_t)sceKernelGetProcessTimeWide(); }
#elif defined(HLE_PSP)
static uint64_t now_us(void) { return hle_plat_pace_now_us(); }
#else
#include <time.h>
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
#endif
static char wmsg[160];
static int wmsg_on;
#define WLOG(...) do { if (!__atomic_load_n(&wmsg_on, __ATOMIC_ACQUIRE)) { snprintf(wmsg, sizeof wmsg, __VA_ARGS__); \
        __atomic_store_n(&wmsg_on, 1, __ATOMIC_RELEASE); } } while (0)

/* ================================================================== VU1 state (the worker thread's) */
#define VU1_MEM_QW 1024                    /* 16 KB data memory */
#define VU1_CODE_N 2048                    /* 16 KB micro memory = 2048 instructions */
static union { float f[VU1_MEM_QW][4]; uint32_t u[VU1_MEM_QW][4]; uint8_t b[VU1_MEM_QW * 16]; } mem;
static uint32_t code_lo[VU1_CODE_N], code_up[VU1_CODE_N];
static uint8_t code_nop[VU1_CODE_N];
static int native_dirty = 1, native_idx = -1;    /* the generated program matching micro memory (vu1x_progs) */
static uint64_t native_runs;      /* bit 0: the upper is NOP, bit 1: the lower is NOP / MOVE with no lane */
static void code_flags(uint32_t a)
{
    uint32_t up = code_up[a], lo = code_lo[a], f = 0;
    if ((up & 0x7FF) == 0x2FF) f |= 1;                                   /* upper NOP (any dest) */
    if (!(up >> 31)) {
        if (lo == 0x8000033Cu) f |= 2;                                   /* lower NOP */
        else if ((lo >> 25) == 0x40 && (lo & 63) >= 60 && ((((lo >> 6) & 31) << 2) | (lo & 3)) == 48 && !((lo >> 21) & 15)) f |= 2;   /* MOVE, no lane */
    }
    code_nop[a] = (uint8_t)f;
}
typedef union { float f[4]; uint32_t u[4]; int32_t i[4]; } V4;
static V4 vf[32], acc;
static uint16_t vi[16];
static float vq, vq_old, vI;
static uint64_t cyc, q_ready;
static uint32_t clip_now, mac_now, status_sticky;
typedef struct { uint64_t at; uint32_t v; } FlagH;
static FlagH clip_hist[8], mac_hist[8];
static unsigned clip_h, mac_h;
static uint32_t tpc;                       /* the address after the last E bit (MSCNT) */
static uint64_t vu_runs, vu_instr, vu_kicks, vu_bad;

/* VIF1 registers */
static uint32_t vif_cl = 1, vif_wl = 1, vif_base, vif_ofst, vif_tops, vif_top, vif_dbf, vif_itops, vif_itop;
static uint32_t vif_mode, vif_mask, vif_row[4], vif_col[4];

static inline float clampf(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    uint32_t e = (u >> 23) & 0xFF;
    if (e == 0xFF) { u = (u & 0x80000000u) | 0x7F7FFFFFu; memcpy(&x, &u, 4); }   /* inf / nan -> +-max */
    else if (e == 0) { u &= 0x80000000u; memcpy(&x, &u, 4); }                    /* denormal -> +-0 */
    return x;
}

static uint32_t flag_at(const FlagH *h, unsigned n, uint32_t now_v, unsigned lat)
{
    /* the newest value set at least lat cycles ago (the flags' pipeline) */
    if (!n) return now_v;
    uint32_t best = h[(n - 1) & 7].v;
    for (unsigned k = 0; k < 8; k++) {
        unsigned idx = (n - 1 - k) & 7;
        if (h[idx].at + lat <= cyc) return h[idx].v;
        best = h[idx].v;
    }
    return best;
}
#define CLIP_READ() flag_at(clip_hist, clip_h, clip_now, 4)
#define MAC_READ() flag_at(mac_hist, mac_h, mac_now, 4)
static void clip_set(uint32_t v) { clip_now = v & 0xFFFFFF; clip_hist[clip_h & 7].at = cyc; clip_hist[clip_h & 7].v = clip_now; clip_h++; }
static void mac_set(uint32_t v) { mac_now = v; mac_hist[mac_h & 7].at = cyc; mac_hist[mac_h & 7].v = v; mac_h++; }

static inline float qval(void) { return cyc >= q_ready ? vq : vq_old; }

/* ================================================================== GIF packets from VU1 memory (XGKICK) */
/* MEGAMIX-VU1THREAD: what a job draws: its GIF packets and, when they are plain meshes, the screen vertices */
typedef struct { uint32_t off, nqw, madr; } RecKick;
typedef struct {
    RecKick *kick; uint32_t nkick, ckick;
    uint8_t *data; uint32_t ndata, cdata;
    GsMeshVert *vert; uint32_t nvert, cvert, prim;
    GsMesh st;
    int mesh;                               /* 1: vert[] is the whole job (st: the mapping it was made with) */
} Result;
static Result *cur;                         /* the running job's */
static int grow(void *pp, uint32_t *cap, uint32_t need, size_t el)
{
    if (need <= *cap) return 1;
    uint32_t nc = *cap ? *cap : 64;
    while (nc < need) nc *= 2;
    void *ob, *nb;
    memcpy(&ob, pp, sizeof ob);
    nb = realloc(ob, nc * el);
    if (!nb) { WLOG("pack: MEGAMIX-VU1: no memory for %u bytes\n", (unsigned)(nc * el)); return 0; }
    memcpy(pp, &nb, sizeof nb);
    *cap = nc;
    return 1;
}
static uint8_t *rec_room(uint32_t nqw, uint32_t madr)
{
    if (!cur || !grow(&cur->kick, &cur->ckick, cur->nkick + 1, sizeof(RecKick)) ||
        !grow(&cur->data, &cur->cdata, cur->ndata + 16 * nqw, 1)) return NULL;
    cur->kick[cur->nkick++] = (RecKick){cur->ndata, nqw, madr};
    uint8_t *d = cur->data + cur->ndata;
    cur->ndata += 16 * nqw;
    return d;
}
static void xgkick(uint32_t qaddr)
{
    uint32_t a = qaddr & (VU1_MEM_QW - 1), n = 0;
    for (int guard = 0; guard < 64 && n < VU1_MEM_QW; guard++) {
        const uint32_t *t = mem.u[(a + n) & (VU1_MEM_QW - 1)];
        uint32_t nloop = t[0] & 0x7FFF, eop = (t[0] >> 15) & 1, flg = (t[1] >> 26) & 3, nreg = (t[1] >> 28) & 15;
        if (!nreg) nreg = 16;
        uint32_t data = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
        n += 1 + data;
        if (eop) break;
    }
    if (n > VU1_MEM_QW) n = VU1_MEM_QW;
    uint8_t *d = rec_room(n, 0x1100C000u + 16 * a);
    if (d) for (uint32_t k = 0; k < n; k++) memcpy(d + 16 * k, mem.u[(a + k) & (VU1_MEM_QW - 1)], 16);
    vu_kicks++;
}

/* ================================================================== the micro-mode interpreter */
static inline float src2(int src, int bc, int ft, int lane)
{
    return src == 1 ? vI : src == 2 ? qval() : bc >= 0 ? vf[ft].f[bc] : vf[ft].f[lane];
}

/* one upper instruction; writes go to *out (VF) / *oacc and are applied by the caller (lower first, upper wins) */
typedef struct { int vfreg; uint32_t mask; V4 val; int accw; V4 accv; } UpOut;

static void mac_from(const V4 *r, uint32_t dest)
{
    uint32_t m = 0;
    for (int l = 0; l < 4; l++) {
        if (!(dest & (8 >> l))) continue;
        uint32_t bit = 3 - l;
        if (r->f[l] == 0.0f) m |= 1u << bit;
        if (r->u[l] >> 31) m |= 1u << (bit + 4);
    }
    mac_set(m);
    status_sticky |= ((m & 0xF) ? 0x40 : 0) | ((m & 0xF0) ? 0x80 : 0);
}

static void upper(uint32_t w, UpOut *o)
{
    uint32_t dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31, f = w & 63;
    int base = -1, bc = -1, src = 0, accd = 0;   /* base: 0 ADD 1 SUB 2 MADD 3 MSUB 4 MAX 5 MINI 6 MUL */
    o->vfreg = -1;
    o->accw = 0;
    if (f < 28) {
        static const int8_t tb[7] = {0, 1, 2, 3, 4, 5, 6};
        if ((f >> 2) > 6) { vu_bad++; return; }
        base = tb[f >> 2];
        bc = f & 3;
    } else if (f < 60) {
        switch (f) {
        case 28: base = 6; src = 2; break;  case 29: base = 4; src = 1; break;  case 30: base = 6; src = 1; break;
        case 31: base = 5; src = 1; break;  case 32: base = 0; src = 2; break;  case 33: base = 2; src = 2; break;
        case 34: base = 0; src = 1; break;  case 35: base = 2; src = 1; break;  case 36: base = 1; src = 2; break;
        case 37: base = 3; src = 2; break;  case 38: base = 1; src = 1; break;  case 39: base = 3; src = 1; break;
        case 40: base = 0; break;           case 41: base = 2; break;           case 42: base = 6; break;
        case 43: base = 4; break;           case 44: base = 1; break;           case 45: base = 3; break;
        case 46: {                                                    /* OPMSUB fd.xyz = ACC - fs.yzx * ft.zxy */
            V4 r = vf[fd];
            r.f[0] = clampf(acc.f[0] - vf[fs].f[1] * vf[ft].f[2]);
            r.f[1] = clampf(acc.f[1] - vf[fs].f[2] * vf[ft].f[0]);
            r.f[2] = clampf(acc.f[2] - vf[fs].f[0] * vf[ft].f[1]);
            o->vfreg = fd; o->mask = 0xE; o->val = r;
            mac_from(&r, 0xE);
            return;
        }
        case 47: base = 5; break;
        default: vu_bad++; return;
        }
    } else {
        uint32_t code = ((w >> 6) & 31) << 2 | (w & 3);
        if (code < 28 && (code >> 2) != 4 && (code >> 2) != 5 && (code >> 2) <= 6) {
            static const int8_t ab[7] = {0, 1, 2, 3, -1, -1, 6};
            base = ab[code >> 2];
            bc = code & 3;
            accd = 1;
        } else {
            V4 r;
            switch (code) {
            case 16: case 17: case 18: case 19: {                      /* ITOF0/4/12/15 */
                static const float sc[4] = {1.0f, 1.0f / 16, 1.0f / 4096, 1.0f / 32768};
                r = vf[ft];
                for (int l = 0; l < 4; l++) if (dest & (8 >> l)) r.f[l] = (float)vf[fs].i[l] * sc[code - 16];
                o->vfreg = ft; o->mask = dest; o->val = r;
                return;
            }
            case 20: case 21: case 22: case 23: {                      /* FTOI0/4/12/15 */
                static const float sc[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
                r = vf[ft];
                for (int l = 0; l < 4; l++) if (dest & (8 >> l)) {
                    double x = (double)vf[fs].f[l] * sc[code - 20];
                    r.i[l] = x >= 2147483647.0 ? 0x7FFFFFFF : x <= -2147483648.0 ? (int32_t)0x80000000 : (int32_t)x;
                }
                o->vfreg = ft; o->mask = dest; o->val = r;
                return;
            }
            case 28: base = 6; src = 2; accd = 1; break;               /* MULAq */
            case 29:                                                   /* ABS */
                r = vf[ft];
                for (int l = 0; l < 4; l++) if (dest & (8 >> l)) r.f[l] = fabsf(vf[fs].f[l]);
                o->vfreg = ft; o->mask = dest; o->val = r;
                return;
            case 30: base = 6; src = 1; accd = 1; break;               /* MULAi */
            case 31: {                                                 /* CLIP fs.xyz against |ft.w| */
                float wv = fabsf(vf[ft].f[3]);
                uint32_t c2 = (clip_now << 6) & 0xFFFFFF;
                if (vf[fs].f[0] > wv) c2 |= 1;  if (vf[fs].f[0] < -wv) c2 |= 2;
                if (vf[fs].f[1] > wv) c2 |= 4;  if (vf[fs].f[1] < -wv) c2 |= 8;
                if (vf[fs].f[2] > wv) c2 |= 16; if (vf[fs].f[2] < -wv) c2 |= 32;
                clip_set(c2);
                return;
            }
            case 32: base = 0; src = 2; accd = 1; break;  case 33: base = 2; src = 2; accd = 1; break;
            case 34: base = 0; src = 1; accd = 1; break;  case 35: base = 2; src = 1; accd = 1; break;
            case 36: base = 1; src = 2; accd = 1; break;  case 37: base = 3; src = 2; accd = 1; break;
            case 38: base = 1; src = 1; accd = 1; break;  case 39: base = 3; src = 1; accd = 1; break;
            case 40: base = 0; accd = 1; break;           case 41: base = 2; accd = 1; break;
            case 42: base = 6; accd = 1; break;           case 44: base = 1; accd = 1; break;
            case 45: base = 3; accd = 1; break;
            case 46: {                                                 /* OPMULA ACC.xyz = fs.yzx * ft.zxy */
                V4 a = acc;
                a.f[0] = clampf(vf[fs].f[1] * vf[ft].f[2]);
                a.f[1] = clampf(vf[fs].f[2] * vf[ft].f[0]);
                a.f[2] = clampf(vf[fs].f[0] * vf[ft].f[1]);
                o->accw = 1; o->accv = a;
                mac_from(&a, 0xE);
                return;
            }
            case 47: return;                                           /* NOP */
            default: vu_bad++; return;
            }
        }
    }
    if (base < 0) { vu_bad++; return; }
    V4 r = accd ? acc : vf[fd];
    for (int l = 0; l < 4; l++) {
        if (!(dest & (8 >> l))) continue;
        float a = vf[fs].f[l], b = src2(src, bc, ft, l), x;
        switch (base) {
        case 0: x = a + b; break;
        case 1: x = a - b; break;
        case 2: x = acc.f[l] + clampf(a * b); break;
        case 3: x = acc.f[l] - clampf(a * b); break;
        case 4: x = a > b ? a : b; break;
        case 5: x = a < b ? a : b; break;
        default: x = a * b; break;
        }
        r.f[l] = clampf(x);
    }
    if (base != 4 && base != 5) mac_from(&r, dest);
    if (accd) { o->accw = 1; o->accv = r; }
    else { o->vfreg = fd; o->mask = dest; o->val = r; }
}

static inline uint32_t qa(int32_t a) { return (uint32_t)a & (VU1_MEM_QW - 1); }
static inline void vi_set(int r, uint32_t v) { if (r) vi[r] = (uint16_t)v; }
static void vf_store_mask(uint32_t addr, int ft, uint32_t dest)
{
    for (int l = 0; l < 4; l++) if (dest & (8 >> l)) mem.u[addr][l] = vf[ft].u[l];
}

/* runs from instruction index pc to the E bit; returns the instruction count */
static void xgkick(uint32_t qaddr);
static int native_run(uint32_t pc)
{
    if (!&vu1x_nprogs || !vu1x_progs || !vu1x_nprogs || getenv_native_off()) return 0;
    if (native_dirty) {
        native_dirty = 0;
        native_idx = -1;
        for (int k = 0; k < vu1x_nprogs && native_idx < 0; k++) {
            const Vu1xProg *p = &vu1x_progs[k];
            int ok = p->at + p->n <= VU1_CODE_N;
            for (uint32_t j = 0; ok && j < p->n; j++)
                ok = code_lo[p->at + j] == p->code[2 * j] && code_up[p->at + j] == p->code[2 * j + 1];
            if (ok) native_idx = k;
        }
        static int said;
        if (said++ < 8) WLOG("pack: MEGAMIX-VU1: micro memory %s\n", native_idx >= 0 ? "= a generated program (native code)" :
                            "not among the generated programs (interpreter)");
    }
    if (native_idx < 0) return 0;
    const Vu1xProg *p = &vu1x_progs[native_idx];
    if (pc < p->at || pc >= p->at + p->n) return 0;
    static Vu1x x;
    x.vf = (float (*)[4])vf; x.acc = acc.f; x.vi = vi; x.mem = mem.f; x.kick = xgkick;
    x.q = vq; x.i = vI; x.clip = clip_now; x.top = vif_top; x.itop = vif_itop;
    vf[0].f[0] = vf[0].f[1] = vf[0].f[2] = 0.0f; vf[0].f[3] = 1.0f;
    int r = p->run(&x, pc);
    if (r < 0) return 0;
    vq = vq_old = x.q; q_ready = 0; vI = x.i;
    if (x.clip != clip_now) clip_set(x.clip);
    tpc = (uint32_t)r & (VU1_CODE_N - 1);
    native_runs++;
    vu_runs++;
    return 1;
}

static void vu1_run(uint32_t pc)
{
    if (native_run(pc & (VU1_CODE_N - 1))) return;
    int ebit_left = -1;                      /* instructions still to run after an E bit (1) */
    int32_t branch_to = -1, branch_slot = 0;
    uint64_t n = 0;
    vu_runs++;
    vf[0].f[0] = vf[0].f[1] = vf[0].f[2] = 0.0f; vf[0].f[3] = 1.0f;
    for (;;) {
        pc &= VU1_CODE_N - 1;
        uint32_t up = code_up[pc], lo = code_lo[pc], nf = code_nop[pc];
        int32_t next = (int32_t)pc + 1;
        UpOut uo;
        if (nf & 1) { uo.vfreg = -1; uo.accw = 0; }
        else upper(up, &uo);
        if (nf & 2) lo = 0x8000033Cu;
        /* lower: reads the registers as they were before this instruction's upper writes */
        int lvf = -1; uint32_t lmask = 0; V4 lval;
        int new_branch = -1;
        if (up >> 31) {
            memcpy(&vI, &lo, 4);                                    /* LOI */
        } else if (nf & 2) {
            /* lower NOP */
        } else if (lo >> 31) {
            if ((lo >> 25) != 0x40) { vu_bad++; }
            else {
                uint32_t f = lo & 63, it = (lo >> 16) & 31, is = (lo >> 11) & 31, id = (lo >> 6) & 31;
                uint32_t dest = (lo >> 21) & 15, fsf = (lo >> 21) & 3, ftf = (lo >> 23) & 3;
                it &= 15; is &= 15; id &= 15;
                uint32_t ft5 = (lo >> 16) & 31, fs5 = (lo >> 11) & 31;
                if (f < 60) {
                    switch (f) {
                    case 48: vi_set(id, vi[is] + vi[it]); break;                    /* IADD */
                    case 49: vi_set(id, vi[is] - vi[it]); break;                    /* ISUB */
                    case 50: { int v = (lo >> 6) & 31; if (v & 16) v -= 32; vi_set(it, vi[is] + v); break; }  /* IADDI */
                    case 52: vi_set(id, vi[is] & vi[it]); break;                    /* IAND */
                    case 53: vi_set(id, vi[is] | vi[it]); break;                    /* IOR */
                    default: vu_bad++; break;
                    }
                } else {
                    uint32_t code = ((lo >> 6) & 31) << 2 | (lo & 3);
                    switch (code) {
                    case 48: lvf = ft5; lmask = dest; lval = vf[fs5]; break;        /* MOVE */
                    case 49: lvf = ft5; lmask = dest;                               /* MR32 */
                        lval.f[0] = vf[fs5].f[1]; lval.f[1] = vf[fs5].f[2]; lval.f[2] = vf[fs5].f[3]; lval.f[3] = vf[fs5].f[0];
                        break;
                    case 52: lvf = ft5; lmask = dest; memcpy(&lval, mem.u[qa(vi[is])], 16); vi_set(is, vi[is] + 1); break;  /* LQI */
                    case 53: vf_store_mask(qa(vi[it]), fs5, dest); vi_set(it, vi[it] + 1); break;                       /* SQI */
                    case 54: vi_set(is, vi[is] - 1); lvf = ft5; lmask = dest; memcpy(&lval, mem.u[qa(vi[is])], 16); break;  /* LQD */
                    case 55: vi_set(it, vi[it] - 1); vf_store_mask(qa(vi[it]), fs5, dest); break;                       /* SQD */
                    case 56: case 57: case 58: {                                     /* DIV / SQRT / RSQRT */
                        if (cyc < q_ready) cyc = q_ready;                            /* a second FDIV op waits */
                        float t = vf[ft5].f[ftf], s = vf[fs5].f[fsf], r;
                        if (code == 57) r = sqrtf(fabsf(t));
                        else if (code == 56) r = t != 0.0f ? s / t : copysignf(FLT_MAX, s) * (signbit(t) ? -1.0f : 1.0f);
                        else { float sq = sqrtf(fabsf(t)); r = sq != 0.0f ? s / sq : copysignf(FLT_MAX, s); }
                        vq_old = vq; vq = clampf(r); q_ready = cyc + (code == 58 ? 13 : 7);
                        break;
                    }
                    case 59: if (cyc < q_ready) cyc = q_ready; break;               /* WAITQ */
                    case 60: vi_set(it, vf[fs5].u[fsf] & 0xFFFF); break;            /* MTIR */
                    case 61: lvf = ft5; lmask = dest;                               /* MFIR */
                        for (int l = 0; l < 4; l++) lval.i[l] = (int16_t)vi[is];
                        break;
                    case 62: {                                                       /* ILWR */
                        uint32_t a = qa(vi[is]);
                        for (int l = 0; l < 4; l++) if (dest & (8 >> l)) { vi_set(it, mem.u[a][l] & 0xFFFF); break; }
                        break;
                    }
                    case 63: {                                                       /* ISWR */
                        uint32_t a = qa(vi[is]);
                        for (int l = 0; l < 4; l++) if (dest & (8 >> l)) mem.u[a][l] = vi[it];
                        break;
                    }
                    case 100: case 123: break;                                       /* MFP / WAITP: no EFU */
                    case 104: vi_set(it, vif_top); break;                            /* XTOP */
                    case 105: vi_set(it, vif_itop); break;                           /* XITOP */
                    case 108: xgkick(vi[is]); break;                                 /* XGKICK */
                    case 64: case 65: case 66: case 67: break;                       /* R register: unused */
                    default: vu_bad++; break;
                    }
                }
            }
        } else {
            uint32_t op = lo >> 25, it = (lo >> 16) & 15, is = (lo >> 11) & 15, dest = (lo >> 21) & 15;
            int32_t imm11 = lo & 0x7FF; if (imm11 & 0x400) imm11 -= 0x800;
            uint32_t ft5 = (lo >> 16) & 31, fs5 = (lo >> 11) & 31;
            switch (op) {
            case 0x00: lvf = ft5; lmask = dest; memcpy(&lval, mem.u[qa(vi[is] + imm11)], 16); break;   /* LQ */
            case 0x01: vf_store_mask(qa(vi[it] + imm11), fs5, dest); break;                         /* SQ */
            case 0x04: { uint32_t a = qa(vi[is] + imm11);                                            /* ILW */
                for (int l = 0; l < 4; l++) if (dest & (8 >> l)) { vi_set(it, mem.u[a][l] & 0xFFFF); break; }
                break; }
            case 0x05: { uint32_t a = qa(vi[is] + imm11);                                            /* ISW */
                for (int l = 0; l < 4; l++) if (dest & (8 >> l)) mem.u[a][l] = vi[it];
                break; }
            case 0x08: vi_set(it, vi[is] + (((lo >> 10) & 0x7800) | (lo & 0x7FF))); break;          /* IADDIU */
            case 0x09: vi_set(it, vi[is] - (((lo >> 10) & 0x7800) | (lo & 0x7FF))); break;          /* ISUBIU */
            case 0x10: vi[1] = (CLIP_READ() == (lo & 0xFFFFFF)); break;                              /* FCEQ */
            case 0x11: clip_set(lo & 0xFFFFFF); break;                                               /* FCSET */
            case 0x12: vi[1] = (CLIP_READ() & lo & 0xFFFFFF) != 0; break;                            /* FCAND */
            case 0x13: vi[1] = ((CLIP_READ() | lo) & 0xFFFFFF) == 0xFFFFFF; break;                   /* FCOR */
            case 0x14: vi[1] = (status_sticky & 0xFFF) == (((lo >> 10) & 0x800) | (lo & 0x7FF)); break;   /* FSEQ */
            case 0x15: status_sticky = (status_sticky & 0x3F) | ((((lo >> 10) & 0x800) | (lo & 0x7FF)) & 0xFC0); break;
            case 0x16: vi_set(it, status_sticky & (((lo >> 10) & 0x800) | (lo & 0x7FF))); break;    /* FSAND */
            case 0x17: vi_set(it, status_sticky | (((lo >> 10) & 0x800) | (lo & 0x7FF))); break;    /* FSOR */
            case 0x18: vi_set(it, (MAC_READ() & 0xFFFF) == vi[is]); break;                          /* FMEQ */
            case 0x1A: vi_set(it, MAC_READ() & vi[is]); break;                                       /* FMAND */
            case 0x1B: vi_set(it, MAC_READ() | vi[is]); break;                                       /* FMOR */
            case 0x1C: vi_set(it, CLIP_READ() & 0xFFF); break;                                       /* FCGET */
            case 0x20: new_branch = (int32_t)pc + 1 + imm11; break;                                  /* B */
            case 0x21: vi_set(it, pc + 2); new_branch = (int32_t)pc + 1 + imm11; break;              /* BAL */
            case 0x24: new_branch = vi[is]; break;                                                   /* JR */
            case 0x25: new_branch = vi[is]; vi_set(it, pc + 2); break;                               /* JALR */
            case 0x28: if (vi[it] == vi[is]) new_branch = (int32_t)pc + 1 + imm11; break;            /* IBEQ */
            case 0x29: if (vi[it] != vi[is]) new_branch = (int32_t)pc + 1 + imm11; break;            /* IBNE */
            case 0x2C: if ((int16_t)vi[is] < 0) new_branch = (int32_t)pc + 1 + imm11; break;         /* IBLTZ */
            case 0x2D: if ((int16_t)vi[is] > 0) new_branch = (int32_t)pc + 1 + imm11; break;         /* IBGTZ */
            case 0x2E: if ((int16_t)vi[is] <= 0) new_branch = (int32_t)pc + 1 + imm11; break;        /* IBLEZ */
            case 0x2F: if ((int16_t)vi[is] >= 0) new_branch = (int32_t)pc + 1 + imm11; break;        /* IBGEZ */
            default: vu_bad++; break;
            }
        }
        /* writes: lower first, the upper wins on the same register */
        if (lvf > 0) for (int l = 0; l < 4; l++) if (lmask & (8 >> l)) vf[lvf].u[l] = lval.u[l];
        if (uo.vfreg > 0) for (int l = 0; l < 4; l++) if (uo.mask & (8 >> l)) vf[uo.vfreg].u[l] = uo.val.u[l];
        if (uo.accw) acc = uo.accv;
        cyc++;
        n++;
        /* control flow: a branch has one delay slot; E ends after the next instruction */
        if (branch_slot) { next = branch_to; branch_slot = 0; }
        if (new_branch >= 0) { branch_to = new_branch & (VU1_CODE_N - 1); branch_slot = 1; }
        if (ebit_left == 0) { tpc = (uint32_t)next & (VU1_CODE_N - 1); break; }
        if (ebit_left > 0) ebit_left--;
        if ((up >> 30) & 1) ebit_left = 0;
        if (n > 4000000) { WLOG("pack: MEGAMIX-VU1: program runaway at %03x - stopped\n", pc); tpc = pc; break; }
        pc = (uint32_t)next;
    }
    vu_instr += n;
}

static void vu1_start(uint32_t pc)
{
    vif_top = vif_tops;
    if (vif_dbf) { vif_dbf = 0; vif_tops = vif_base; }
    else { vif_dbf = 1; vif_tops = (vif_base + vif_ofst) & (VU1_MEM_QW - 1); }
    vif_itop = vif_itops;
    vu1_run(pc);
}

/* ================================================================== VIF1 */
static void unpack(uint32_t code, const uint8_t *d, uint32_t nel)
{
    uint32_t cmd = (code >> 24) & 0x7F, imm = code & 0xFFFF;
    if ((cmd & 0x1F) == 0x0C && vif_mode == 0 && (vif_cl == vif_wl || vif_wl <= 1 && vif_cl <= 1)) {   /* V4-32, no mask */
        uint32_t a = (imm & 0x3FF) + ((imm & 0x8000) ? vif_tops : 0), num = ((code >> 16) & 0xFF) ? (code >> 16) & 0xFF : 256;
        if (num > nel) num = nel;
        for (uint32_t k = 0; k < num; k++) memcpy(mem.u[(a + k) & (VU1_MEM_QW - 1)], d + 16 * k, 16);
        return;
    }
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3, msk = (cmd >> 4) & 1, usn = (imm >> 14) & 1;
    uint32_t addr = imm & 0x3FF;
    if (imm & 0x8000) addr += vif_tops;
    uint32_t num = (code >> 16) & 0xFF; if (!num) num = 256;
    uint32_t cl = vif_cl ? vif_cl : 1, wl = vif_wl ? vif_wl : 1;
    uint32_t bits = vl == 0 ? 32 : vl == 1 ? 16 : 8, comps = vn + 1, rd = 0;
    for (uint32_t k = 0; k < num; k++) {
        uint32_t cyc_i = k % wl, a = (addr + (k / wl) * (cl > wl ? cl : wl) + cyc_i) & (VU1_MEM_QW - 1);
        int filling = wl > cl && cyc_i >= cl;
        uint32_t v[4] = {0, 0, 0, 0};
        if (!filling && rd < nel) {
            if (vl == 3 && vn == 3) {                              /* V4-5: RGBA5551 */
                uint16_t p = (uint16_t)(d[rd * 2] | d[rd * 2 + 1] << 8);
                v[0] = (p & 31) << 3; v[1] = ((p >> 5) & 31) << 3; v[2] = ((p >> 10) & 31) << 3; v[3] = (p >> 15) << 7;
            } else {
                for (uint32_t cpn = 0; cpn < comps; cpn++) {
                    uint32_t o = (rd * comps + cpn) * (bits / 8), x;
                    if (bits == 32) x = d[o] | d[o + 1] << 8 | d[o + 2] << 16 | (uint32_t)d[o + 3] << 24;
                    else if (bits == 16) { x = d[o] | d[o + 1] << 8; if (!usn) x = (uint32_t)(int32_t)(int16_t)x; }
                    else { x = d[o]; if (!usn) x = (uint32_t)(int32_t)(int8_t)x; }
                    v[cpn] = x;
                }
                if (comps == 1) v[1] = v[2] = v[3] = v[0];          /* S-xx: every lane */
                else if (comps == 2) { v[2] = v[0]; v[3] = v[1]; }  /* V2: x y x y (as the hardware) */
            }
            rd++;
        }
        for (int l = 0; l < 4; l++) {
            uint32_t m = msk ? (vif_mask >> ((cyc_i < 4 ? cyc_i : 3) * 8 + l * 2)) & 3 : (filling ? 1u : 0u);
            if (comps == 3 && l == 3 && !msk && !filling) continue;  /* V3: w kept */
            uint32_t out;
            if (m == 0) {
                out = v[l];
                if (vif_mode == 1) out += vif_row[l];
                else if (vif_mode == 2) { vif_row[l] += v[l]; out = vif_row[l]; }
            } else if (m == 1) out = vif_row[l];
            else if (m == 2) out = vif_col[cyc_i < 4 ? cyc_i : 3];
            else continue;                                          /* write-protected */
            mem.u[a][l] = out;
        }
    }
}

static uint32_t unpack_bytes(uint32_t code, uint32_t vcl, uint32_t vwl)
{
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF;
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    if (!num) num = 256;
    uint32_t cl = vcl ? vcl : 1, wl = vwl ? vwl : 1, el = num;
    if (wl > cl) el = cl * (num / wl) + (num % wl < cl ? num % wl : cl);
    uint32_t b = vl == 3 ? el * 2 : el * (vn + 1) * (vl == 0 ? 4 : vl == 1 ? 2 : 1);
    return (b + 3) & ~3u;
}

/* one command at s (n bytes available): its size in bytes, or 0 if it is not complete yet */
static uint32_t vif_cmd(const uint8_t *s, uint32_t n)
{
    if (n < 4) return 0;
    uint32_t code = s[0] | s[1] << 8 | s[2] << 16 | (uint32_t)s[3] << 24;
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    if (cmd >= 0x60) {
        uint32_t b = unpack_bytes(code, vif_cl, vif_wl);
        if (n < 4 + b) return 0;
        uint32_t nel = 0, vl = cmd & 3, vn = (cmd >> 2) & 3;
        nel = vl == 3 ? b / 2 : b / ((vn + 1) * (vl == 0 ? 4 : vl == 1 ? 2 : 1));
        unpack(code, s + 4, nel);
        return 4 + b;
    }
    switch (cmd) {
    case 0x00: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: return 4;   /* NOP MSKPATH3 MARK FLUSH* */
    case 0x01: vif_cl = imm & 0xFF; vif_wl = (imm >> 8) & 0xFF; return 4;         /* STCYCL */
    case 0x02: vif_ofst = imm & 0x3FF; vif_dbf = 0; vif_tops = vif_base; return 4;   /* OFFSET */
    case 0x03: vif_base = imm & 0x3FF; return 4;                                  /* BASE */
    case 0x04: vif_itops = imm & 0x3FF; return 4;                                 /* ITOP */
    case 0x05: vif_mode = imm & 3; return 4;                                      /* STMOD */
    case 0x14: case 0x15: vu1_start(imm); return 4;                               /* MSCAL / MSCALF */
    case 0x17: vu1_start(tpc); return 4;                                          /* MSCNT */
    case 0x20: if (n < 8) return 0; memcpy(&vif_mask, s + 4, 4); return 8;        /* STMASK */
    case 0x30: if (n < 20) return 0; memcpy(vif_row, s + 4, 16); return 20;       /* STROW */
    case 0x31: if (n < 20) return 0; memcpy(vif_col, s + 4, 16); return 20;       /* STCOL */
    case 0x4A: {                                                                  /* MPG */
        uint32_t ni = num ? num : 256, b = ni * 8;
        if (n < 4 + b) return 0;
        static int said;
        if (said++ < 16) WLOG("pack: MEGAMIX-VU1: MPG %u instructions at %03x\n", ni, imm);
        for (uint32_t k = 0; k < ni; k++) {
            uint32_t a = (imm + k) & (VU1_CODE_N - 1);
            memcpy(&code_lo[a], s + 4 + 8 * k, 4);
            memcpy(&code_up[a], s + 8 + 8 * k, 4);
            code_flags(a);
            native_dirty = 1;
        }
        return 4 + b;
    }
    case 0x50: case 0x51: {                                                       /* DIRECT / DIRECTHL: path 2 */
        uint32_t q = imm ? imm : 65536, b = q * 16;
        if (n < 4 + b) return 0;
        /* the data starts at the next 16-byte boundary of the stream (the VIF code sits in the word before) */
        { uint8_t *d = rec_room(q, 0x10005000u); if (d) memcpy(d, s + 4, b); }
        return 4 + b;
    }
    default: {
        static int said;
        if (said++ < 8) WLOG("pack: MEGAMIX-VU1: unknown VIF code %08x - the rest of this transfer dropped\n", code);
        return n;
    }
    }
}

static uint32_t vif_parse(const uint8_t *b, uint32_t n)        /* -> bytes consumed (the rest: an incomplete command) */
{
    uint32_t pos = 0;
    while (pos < n) {
        uint32_t used = vif_cmd(b + pos, n - pos);
        if (!used) break;
        pos += used;
    }
    return pos;
}

/* ================================================================== MEGAMIX-VU1THREAD
 * The VIF1 + VU1 model runs on a thread of its own (another core of the Vita). Every menu object (a call of the
 * packet builder fn_00149400) has an entry with its last finished drawing:
 *   - the builder hook: when the mesh changed (obj + 280 = 0) the game's builder runs and its packet is copied into
 *     the entry's job; the packet is taken out of the game's VIF1 chain, a marker (VIF MARK + the entry's number) goes
 *     in its place. The mesh rarely changes: the motion is in the matrices of the stream, so the job is run again
 *     with them when the object is due (vu1_rate);
 *   - the VIF1 stream: at a marker the job goes to the worker and the entry's last finished drawing goes to the
 *     renderer (the first time, or after a change of the object: the worker's result is awaited). Everything else in
 *     the stream (microprograms, constants) goes to the worker in order; DIRECT goes to the renderer at once.
 * cfg bm_vu1_thread=0: the jobs run on the game's thread. */
#define MARK_ID 0x5A00u
#define NENT 64
typedef struct {
    uint32_t obj, nth, key[4], look;
    uint64_t seen, built;                   /* main-loop iterations: last drawn, last built */
    int fresh;                              /* MEGAMIX-VU1FRESH: it just came to the screen and has not been drawn yet */
    int used, valid, pending, dirty;        /* pending: 1 = built, waits for its marker, 2 = with the worker */
    int done;                               /* set by the worker */
    uint8_t *job; uint32_t njob, cjob;
    GsMesh st; int st_ok;
    Result res[2]; int front;
} Entry;
static Entry ent[NENT];
typedef struct { Entry *e; uint8_t *b; uint32_t n; } Job;      /* e NULL: stream bytes b (freed by the worker) */
#define NJOB 256
static Job jobs[NJOB];
static unsigned jw, jr;                     /* written by the game's thread / by the worker */
static uint64_t wk_us, vif_us, draw_us, bld_us, wait_us, bld_calls, n_built, n_done, n_wait, n_self, prof_it0;
static uint32_t fpmode;
static Result anon;                         /* programs started by the stream itself: before every object one that only
                                               prepares its matrices. Should one draw, anon_draws: wait for them */
static int anon_draws;

static int want_done;                       /* the game's thread sleeps on s_done (WAIT_WHILE) */

static void run_job(Job *j)
{
    uint64_t t0 = now_us();
    if (!j->e) {
        cur = &anon;
        anon.nkick = anon.ndata = 0;
        vif_parse(j->b, j->n);
        cur = NULL;
        if (anon.nkick) __atomic_store_n(&anon_draws, 1, __ATOMIC_RELEASE);
        free(j->b);
        wk_us += now_us() - t0;
        return;
    }
    Entry *e = j->e;
    Result *r = &e->res[!e->front];
    r->nkick = r->ndata = r->nvert = 0;
    r->prim = 0xFFFFFFFFu;
    r->mesh = 0;
    r->st = e->st;
    cur = r;
    vif_parse(e->job, e->njob);
    cur = NULL;
    if (e->st_ok && gsge_mesh_convert) {
        r->mesh = 1;
        for (uint32_t k = 0; k < r->nkick && r->mesh; k++) {
            if (!grow(&r->vert, &r->cvert, r->nvert + 3 * r->kick[k].nqw, sizeof(GsMeshVert))) { r->mesh = 0; break; }
            int n = gsge_mesh_convert(&r->st, r->data + r->kick[k].off, r->kick[k].nqw, r->vert + r->nvert,
                                      r->cvert - r->nvert, &r->prim);
            if (n < 0) r->mesh = 0; else r->nvert += (uint32_t)n;
        }
    }
    wk_us += now_us() - t0;
    n_done++;
    __atomic_store_n(&e->done, 1, __ATOMIC_RELEASE);
}

#ifdef HLE_VITA
#include <psp2/kernel/threadmgr.h>
static SceUID s_job = -1, s_done = -1;
static void job_post(void) { sceKernelSignalSema(s_job, 1); }
static void job_wait(void) { sceKernelWaitSema(s_job, 1, NULL); }
static void done_post(void) { sceKernelSignalSema(s_done, 1); }
static void done_wait(void) { SceUInt us = 20000; sceKernelWaitSema(s_done, 1, &us); }
static uint32_t fp_get(void) { uint32_t v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); return v; }
static void fp_set(uint32_t v) { __asm__ volatile("vmsr fpscr, %0" :: "r"(v)); }
static void worker(void);
static int w_entry(SceSize n, void *a) { (void)n; (void)a; worker(); return 0; }
static int worker_start(void)
{
    s_job = sceKernelCreateSema("mmx_vu1_job", 0, 0, 0x7FFFFFFF, NULL);
    s_done = sceKernelCreateSema("mmx_vu1_done", 0, 0, 0x7FFFFFFF, NULL);
    if (s_job < 0 || s_done < 0) return 0;
    SceUID t = sceKernelCreateThread("mmx_vu1", w_entry, 0x10000100, 256 * 1024, 0, 0x20000, NULL);   /* user core 1 */
    if (t < 0) t = sceKernelCreateThread("mmx_vu1", w_entry, 0x10000100, 256 * 1024, 0, 0, NULL);
    return t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
}
#elif defined(HLE_PSP)
static void job_post(void) {}
static void done_wait(void) {}
static uint32_t fp_get(void) { return 0; }
static int worker_start(void) { return 0; }
#else
#include <pthread.h>
#include <semaphore.h>
#include <fenv.h>
static sem_t s_job, s_done;
static void job_post(void) { sem_post(&s_job); }
static void job_wait(void) { while (sem_wait(&s_job)) {} }
static void done_post(void) { sem_post(&s_done); }
static void done_wait(void) { while (sem_wait(&s_done)) {} }
static uint32_t fp_get(void) { return (uint32_t)fegetround(); }
static void fp_set(uint32_t v) { fesetround((int)v); }
static void worker(void);
static void *w_entry(void *a) { (void)a; worker(); return NULL; }
static int worker_start(void)
{
    pthread_t t;
    sem_init(&s_job, 0, 0); sem_init(&s_done, 0, 0);
    return pthread_create(&t, NULL, w_entry, NULL) == 0;
}
#endif
#ifndef HLE_PSP
static void worker(void)
{
    fp_set(fpmode);                         /* the guest's rounding, as on the game's thread */
    for (;;) {
        job_wait();
        run_job(&jobs[jr % NJOB]);
        __atomic_store_n(&jr, jr + 1, __ATOMIC_RELEASE);
        if (__atomic_exchange_n(&want_done, 0, __ATOMIC_SEQ_CST)) done_post();
    }
}
#endif
/* the game's thread sleeps until cond is false. The worker signals only when someone sleeps (want_done): it used to signal
   after every job, and nobody took those signals while the drawings came in time - 80000 of them after some minutes, and
   the next real wait took them one by one (6.4 us each: a pause of half a second at the next screen), on the worker's
   core, so that the worker could not even start */
static uint64_t n_sleep;
#define WAIT_WHILE(cond) do { \
        __atomic_exchange_n(&want_done, 1, __ATOMIC_SEQ_CST); \
        if (!(cond)) { __atomic_exchange_n(&want_done, 0, __ATOMIC_SEQ_CST); break; } \
        n_sleep++; \
        done_wait(); \
    } while (1)
static int w_state = -1;                    /* -1 not tried, 0 on the game's thread, 1 running */
static unsigned jobs_left(void) { return jw - __atomic_load_n(&jr, __ATOMIC_ACQUIRE); }
static void submit(Entry *e, uint8_t *b, uint32_t n)
{
    if (w_state < 0) {
        const char *v = hle_cfg_get("bm_vu1_thread");
        fpmode = fp_get();
        w_state = !(v && *v == '0') && worker_start();
        LOG("pack: MEGAMIX-VU1: VU1 %s (cfg bm_vu1_thread)\n", w_state ? "on a thread of its own" : "on the game's thread");
    }
    Job j = {e, b, n};
    if (!w_state) { run_job(&j); return; }
    if (jobs_left() >= NJOB) WAIT_WHILE(jobs_left() >= NJOB);
    jobs[jw % NJOB] = j;
    __atomic_store_n(&jw, jw + 1, __ATOMIC_RELEASE);
    job_post();
}
static void drain(void) { if (w_state == 1) WAIT_WHILE(jobs_left()); }
static void collect(Entry *e)               /* a finished drawing becomes the current one */
{
    if (e->pending != 2 || !__atomic_load_n(&e->done, __ATOMIC_ACQUIRE)) return;
    e->front = !e->front;
    e->valid = 1;
    e->fresh = 0;
    e->pending = 0;
    e->done = 0;
}
static void await(Entry *e)
{
    uint64_t t0 = now_us();
    WAIT_WHILE((collect(e), e->pending == 2));
    wait_us += now_us() - t0;
    n_wait++;
}
static void draw(Result *r, const GsMesh *st, int st_ok)
{
    uint64_t t0 = now_us();
    if (r->mesh && st_ok && memcmp(&r->st, st, sizeof *st)) {   /* the mapping changed since (screen mode...): again */
        r->st = *st;
        r->nvert = 0;
        r->prim = 0xFFFFFFFFu;
        for (uint32_t k = 0; k < r->nkick; k++) {
            int n = gsge_mesh_convert(st, r->data + r->kick[k].off, r->kick[k].nqw, r->vert + r->nvert,
                                      r->cvert - r->nvert, &r->prim);
            if (n < 0) { r->mesh = 0; break; }
            r->nvert += (uint32_t)n;
        }
    }
    if (r->mesh && st_ok) { if (r->nvert) gsge_mesh_draw(r->vert, r->nvert, r->prim); }
    else for (uint32_t k = 0; k < r->nkick; k++) hle_pack_gif_data(r->data + r->kick[k].off, r->kick[k].nqw, r->kick[k].madr);
    draw_us += now_us() - t0;
}

/* ------------------------------------------------------------------ the game's side: the VIF1 stream */
static uint8_t *sbuf;                       /* the stream bytes not consumed yet (a command can span transfers) */
static uint32_t sn, scap;
static uint8_t *fwd;                        /* commands for the worker */
static uint32_t nfwd, cfwd, m_cl = 1, m_wl = 1;
static int fwd_run;                         /* fwd starts a program */
static void flush_fwd(void)
{
    uint8_t *b = nfwd ? malloc(nfwd) : NULL;
    if (b) {
        memcpy(b, fwd, nfwd);
        submit(NULL, b, nfwd);
        n_self += (uint64_t)fwd_run;
        if (fwd_run && __atomic_load_n(&anon_draws, __ATOMIC_ACQUIRE)) {                      /* a program outside the menu objects: its drawing belongs here */
            static int said;
            if (!said++) LOG("pack: MEGAMIX-VU1: the stream itself starts programs that draw - waiting for them\n");
            drain();
            anon.mesh = 0;
            draw(&anon, NULL, 0);
        }
    }
    nfwd = 0;
    fwd_run = 0;
}
static void marker(uint32_t k)
{
    Entry *e = &ent[k % NENT];
    if (!e->used) return;
    GsMesh st;
    int ok = gsge_mesh_state ? gsge_mesh_state(&st) : 0;
    if (!ok) memset(&st, 0, sizeof st);
    if (e->pending == 1) {
        e->st = st;
        e->st_ok = ok;
        e->pending = 2;
        submit(e, NULL, 0);
    }
    /* no drawing yet, or the worker is far behind: wait for it. MEGAMIX-VU1FRESH: not for an object that is new on the screen:
       a new screen brings 11 at once (20 ms to build, 44 ms on the worker, and the game stood still), under a black or white
       picture that is only beginning to clear. They come as they get ready, in less than the time of that wait */
    collect(e);
    if (e->pending == 2 && hle_mainloop_iters - e->built > (e->fresh ? 12 : e->valid ? 4 : 0)) await(e);
    else if (e->pending == 2 && !e->valid && !e->fresh) await(e);
    if (e->valid) draw(&e->res[e->front], &st, ok);
}
static uint32_t main_cmd(const uint8_t *s, uint32_t n)         /* one command: its bytes, 0 = not complete */
{
    if (n < 4) return 0;
    uint32_t code;
    memcpy(&code, s, 4);
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF, len = 4;
    if (cmd >= 0x60) len = 4 + unpack_bytes(code, m_cl, m_wl);
    else switch (cmd) {
    case 0x07: if ((imm & 0xFF00) == MARK_ID) { flush_fwd(); marker(imm & 0xFF); } return 4;
    case 0x00: case 0x06: case 0x10: case 0x11: case 0x13: return 4;
    case 0x01: m_cl = imm & 0xFF; m_wl = (imm >> 8) & 0xFF; break;
    case 0x14: case 0x15: case 0x17: fwd_run = 1; break;
    case 0x20: len = 8; break;
    case 0x30: case 0x31: len = 20; break;
    case 0x4A: len = 4 + (num ? num : 256) * 8; break;
    case 0x50: case 0x51:
        len = 4 + (imm ? imm : 65536) * 16;
        if (n < len) return 0;
        if (fwd_run) flush_fwd();
        hle_pack_gif_data(s + 4, (len - 4) / 16, 0x10005000u);
        return len;
    default: break;
    }
    if (n < len) return 0;
    if (grow(&fwd, &cfwd, nfwd + len, 1)) { memcpy(fwd + nfwd, s, len); nfwd += len; }
    return len;
}
static uint32_t main_parse(const uint8_t *b, uint32_t n)
{
    uint32_t pos = 0;
    while (pos < n) {
        uint32_t used = main_cmd(b + pos, n - pos);
        if (!used) break;
        pos += used;
    }
    return pos;
}
static void prof_tick(void)
{
    if (__atomic_load_n(&wmsg_on, __ATOMIC_ACQUIRE)) { LOG("%s", wmsg); __atomic_store_n(&wmsg_on, 0, __ATOMIC_RELEASE); }
    if (!prof_it0) prof_it0 = hle_mainloop_iters;
    double n = (double)(hle_mainloop_iters - prof_it0);
    if (n < 300) return;
    if (bld_calls)
        LOG("pack: MEGAMIX-VU1: per frame over %.0f frames: packet builder %.2f ms (%.1f objects, %.2f built), VIF1 stream %.2f ms (of it "
            "drawing %.2f ms, waiting %.2f ms / %.2f times, %llu sleeps); VU1 worker %.2f ms, %.1f objects (rate %d), %.2f others; %llu native programs in all\n",
            n, bld_us / n / 1000.0, bld_calls / n, n_built / n, vif_us / n / 1000.0, draw_us / n / 1000.0, wait_us / n / 1000.0, n_wait / n,
            (unsigned long long)n_sleep,
            wk_us / n / 1000.0, n_done / n, vu1_rate(), n_self / n, (unsigned long long)native_runs);
    prof_it0 = hle_mainloop_iters;
    n_built = n_self = 0;
    vif_us = bld_us = bld_calls = draw_us = wait_us = n_sleep = n_wait = wk_us = n_done = 0;
}
void hle_pack_vif1_data(const uint8_t *p, uint32_t bytes)
{
    if (!p || !bytes || !vu1_on()) return;
    uint64_t t0 = now_us();
    if (sn) {                                                   /* a command waits for its data: complete it first */
        if (!grow(&sbuf, &scap, sn + bytes, 1)) { sn = 0; return; }
        memcpy(sbuf + sn, p, bytes);
        sn += bytes;
        uint32_t used = main_parse(sbuf, sn);
        if (used) memmove(sbuf, sbuf + used, sn - used);
        sn -= used;
    } else {
        uint32_t used = main_parse(p, bytes);
        if (used < bytes && grow(&sbuf, &scap, bytes - used, 1)) { sn = bytes - used; memcpy(sbuf, p + used, sn); }
    }
    if (sn > (8u << 20)) { LOG("pack: MEGAMIX-VU1: VIF1 stream out of step - reset\n"); sn = 0; }
    vif_us += now_us() - t0;
    prof_tick();
}

/* ------------------------------------------------------------------ the packet builder fn_00149400(obj) */
static void vs_sw(uint32_t a, uint32_t v) { memcpy(hle_ram + (a & (HLE_RAM_SIZE - 1)), &v, 4); }
static void skip_build(uint32_t o)          /* the object's state as the builder leaves it (the old VU1-SKIP) */
{
    if (gw(o + 272) == 0) {
        vs_sw(o + 496, 0); vs_sw(o + 500, 0); vs_sw(o + 504, 0); vs_sw(o + 508, 0);
    } else {
        float f = (float)(int32_t)gw(o + 236);
        uint32_t u;
        memcpy(&u, &f, 4);
        vs_sw(o + 508, u);
    }
    vs_sw(o + 280, 1);
}
static Entry *entry_of(uint32_t o)
{
    static uint64_t it;
    static uint32_t called[NENT]; static int nc;
    if (it != hle_mainloop_iters) { it = hle_mainloop_iters; nc = 0; }
    uint32_t nth = 0;                       /* the same object drawn more than once in a frame */
    for (int k = 0; k < nc; k++) nth += called[k] == o;
    if (nc < NENT) called[nc++] = o;
    Entry *f = NULL;
    for (int k = 0; k < NENT; k++) {
        Entry *e = &ent[k];
        collect(e);
        if (e->used && e->obj == o && e->nth == nth) return e;
        if (e->pending == 2) continue;
        if (!f || (f->used && (!e->used || e->seen < f->seen))) f = e;
    }
    if (!f || (f->used && f->seen + 1 >= it)) return NULL;
    f->used = 1; f->obj = o; f->nth = nth; f->fresh = 1; f->valid = 0; f->pending = 0; f->done = 0; f->dirty = 1; f->seen = 0;
    return f;
}
/* the builder's packet [a, end): DMA tags and their data -> the VIF bytes, as the DMA controller passes them */
static int flatten(Entry *e, uint32_t a, uint32_t end)
{
    e->njob = 0;
    while (a < end) {
        const uint8_t *t = (const uint8_t *)gptr(a, 16);
        if (!t) return 0;
        uint32_t w0, addr, data;
        memcpy(&w0, t, 4); memcpy(&addr, t + 4, 4);
        uint32_t n = (w0 & 0xFFFF) * 16, id = (w0 >> 28) & 7;
        if (id == 1) { data = a + 16; a = data + n; }
        else if (id == 3 || id == 4) { data = addr & 0x7FFFFFFFu; a += 16; }
        else return 0;
        const uint8_t *d = n ? (const uint8_t *)gptr(data, n) : t;
        if (!d || !grow(&e->job, &e->cjob, e->njob + 8 + n, 1)) return 0;
        memcpy(e->job + e->njob, t + 8, 8);
        memcpy(e->job + e->njob + 8, d, n);
        e->njob += 8 + n;
    }
    return a == end;
}
HLE_FN(mmx_vu1_packet)
{
    uint32_t o = ARG(0);
    int rate = vu1_rate();
    if (!rate) { skip_build(o); return; }
    uint64_t t0 = now_us(), it = hle_mainloop_iters;
    uint32_t pk = gw((uint32_t)c->r[28].d[0] - 32648u) + 16;    /* where the game keeps its packet pointer */
    uint32_t a = gw(pk);
    Entry *e = entry_of(o);
    bld_calls++;
    if (!e) { fn_00149400__guest(c); bld_us += now_us() - t0; return; }
    uint32_t key[4] = {gw(o + 132), gw(o + 136), gw(o + 140), gw(o + 272)}, look = gw(o + 236) ^ gw(o + 284) << 8;
    for (uint32_t k = 208; k <= 228; k += 4) look = look * 31 + gw(o + k);
    if (e->seen + 3 < it || memcmp(key, e->key, sizeof key)) {  /* a new screen or another mesh: not the old drawing */
        if (e->pending == 2) await(e);
        e->fresh = !e->valid || e->seen + 3 < it;               /* not one that is on the screen now: that one would blink */
        e->valid = e->pending = 0;
        e->dirty = 1;
    }
    if (e->pending == 1 && e->built + 2 < it) { e->pending = 0; e->dirty = 1; }   /* its marker never came */
    memcpy(e->key, key, sizeof key);
    e->seen = it;
    if (gw(o + 280) == 0 || look != e->look) e->dirty = 1;      /* +280 = 0: the game moved it since the last build */
    e->look = look;
    int k = (int)(e - ent);
    int due = !e->pending && (!e->valid || it - e->built >= (uint64_t)rate);
    static uint64_t b_it, b_us;                                 /* MEGAMIX-VU1FRESH: new objects: a few ms of building a frame */
    if (b_it != it) { b_it = it; b_us = 0; }
    if (due && e->dirty && e->fresh && b_us > 3500) due = 0;
    if (due && !e->dirty) {                                     /* the same mesh, new matrices from the stream */
        e->pending = 1;
        e->built = it;
        skip_build(o);
    } else if (due) {
        n_built++;
        vs_sw(o + 280, 0);
        fn_00149400__guest(c);
        if (!flatten(e, a, gw(pk))) {                           /* not the packet we know: leave it to the stream */
            static int said;
            if (!said++) LOG("pack: MEGAMIX-VU1: object %08x: packet %08x-%08x not understood\n", o, a, gw(pk));
            bld_us += now_us() - t0;
            return;
        }
        e->pending = 1;
        e->dirty = 0;
        e->built = it;
        b_us += now_us() - t0;
    } else skip_build(o);
    vs_sw(a, 0x10000000u); vs_sw(a + 4, 0);                     /* DMA cnt, no data: VIF MARK (entry), NOP */
    vs_sw(a + 8, 0x07000000u | MARK_ID | (uint32_t)k); vs_sw(a + 12, 0);
    vs_sw(pk, a + 16);
    bld_us += now_us() - t0;
}
