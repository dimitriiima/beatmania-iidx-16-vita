/* mmx_tile.c - MEGAMIX-TILES: a panel that the game draws as 1,216 small sprites a frame, made faster.
 *
 * While the side panel of the song screen opens or closes, fn_001fcaa0 draws it as 38 x 32 blocks of 8 x 11, each with a
 * call of the game's sprite function (fn_0012fc30): texture searched by number, palette page, scaling, one packet of 10
 * quadwords linked to its layer. From one block to the next only the position and the texture coordinates change, so:
 *  - the first block of a run goes through the original, and what it wrote is checked to be the usual packet;
 *  - the next ones, with the same other arguments and with nothing written to the packet list since, are that packet with
 *    its two UV and two XYZ registers worked out here (the same integer arithmetic).
 * Anything else goes to the original. ps2rc.cfg: bm_tiles=0 = always the original. */
#include <stdint.h>
#include <string.h>
#include "hle.h"
#include "hle_cfg.h"

void fn_0012fc30__guest(R5900Ctx *c);

#define OPEN_RA 0x001fcd78u                 /* the calls in fn_001fcaa0's two block loops: the panel opens, */
#define CLOSE_RA 0x001fcf9cu                /* the blocks fly away */
#define PKT 160u
#define NKEY 13

static struct { int ok; uint32_t key[NKEY], pkt, head_at; int32_t du, dv; uint64_t z; } last;

static inline uint64_t g8(uint32_t a) { uint64_t v; memcpy(&v, hle_ram + a, 8); return v; }
static inline void p8(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void p4(uint32_t a, uint32_t v) { memcpy(hle_ram + a, &v, 4); }

typedef struct { uint64_t uv0, uv1, xy0, xy1; } Regs;
static int regs_of(const R5900Ctx *c, uint32_t sp, Regs *r)          /* 0: out of the usual range */
{
    int32_t x = (int32_t)c->r[5].d[0], y = (int32_t)c->r[6].d[0], sx = (int32_t)c->r[7].d[0], sy = (int32_t)c->r[8].d[0];
    int32_t cx = (int32_t)c->r[9].d[0], cy = (int32_t)c->r[10].d[0];
    int32_t u = (int16_t)c->r[11].d[0] + last.du, v = (int16_t)gw(sp) + last.dv, w = (int16_t)gw(sp + 8), h = (int16_t)gw(sp + 16);
    if ((uint32_t)u > 1023u || (uint32_t)v > 1023u || (uint32_t)w > 1023u || (uint32_t)h > 1023u) return 0;
    if ((uint32_t)(sx + 1000) > 2000u || (uint32_t)(sy + 1000) > 2000u || (uint32_t)(cx + 2000) > 4000u || (uint32_t)(cy + 2000) > 4000u)
        return 0;
    int32_t x0 = x + -cx * sx / 100 + 1728, x1 = x + (w - cx) * sx / 100 + 1728;
    int32_t y0 = y + -cy * sy / 100 + 1808, y1 = y + (h - cy) * sy / 100 + 1808;
    if ((uint32_t)(x0 - 1) > 4000u || (uint32_t)(x1 - 1) > 4000u || (uint32_t)(y0 - 1) > 4000u || (uint32_t)(y1 - 1) > 4000u) return 0;
    r->uv0 = (uint32_t)(u << 4 | v << 20);
    r->uv1 = (uint64_t)(uint32_t)((u + w) << 4) | (uint64_t)(uint32_t)((v + h) << 4) << 16;
    r->xy0 = (uint32_t)((x0 << 4) - 8) | (uint32_t)((y0 << 4) - 8) << 16;
    r->xy1 = (uint32_t)((x1 << 4) - 8) | (uint32_t)((y1 << 4) - 8) << 16;
    return 1;
}
static void key_of(const R5900Ctx *c, uint32_t sp, uint32_t k[NKEY])
{
    uint32_t gp = (uint32_t)c->r[28].d[0];
    k[0] = (uint32_t)c->r[4].d[0]; k[1] = (uint32_t)c->r[7].d[0]; k[2] = (uint32_t)c->r[8].d[0]; k[3] = (uint32_t)c->r[9].d[0];
    k[4] = (uint32_t)c->r[10].d[0]; k[5] = gw(sp + 24); k[6] = gw(sp + 32); k[7] = gw(sp + 40) & 0xFFFFu; k[8] = gw(sp + 48);
    k[9] = gw(sp + 56); k[10] = gw(gp - 31656u); k[11] = gw(0x7f6d80u); k[12] = gp;
}
/* the packet the original just wrote at p: the usual one? then remember it */
static void learn(const R5900Ctx *c, uint32_t sp, const uint32_t k[NKEY], uint32_t u, uint32_t v, uint32_t p, uint32_t old_head, uint32_t gp)
{
    (void)sp; (void)c;
    if (k[8] || k[9] > 64u || (p & 15u) || p < 0x100000u || p + 2 * PKT > HLE_RAM_SIZE) return;
    uint32_t at = 0x0038d104u + 16u * k[9];                          /* the layer's list */
    if (gw(gp - 31664u) != p + PKT || gw(at) != p || gw(p) != 0x20000009u || gw(p + 4) != old_head) return;
    if (g8(p + 16) != 0x10ab400000008008ull || g8(p + 24) != 14 || g8(p + 40) != 6 || g8(p + 72) != 1 || g8(p + 88) != 3 ||
        g8(p + 104) != 5 || g8(p + 120) != 3 || g8(p + 136) != 5) return;
    uint64_t uv = g8(p + 80), a = g8(p + 96), b = g8(p + 128);
    if (uv >> 32 || (uv & 0xC00FC00Full) || a >> 32 != b >> 32) return;
    memcpy(last.key, k, sizeof last.key);
    last.du = (int32_t)(uv >> 4 & 0x3FF) - (int16_t)u;
    last.dv = (int32_t)(uv >> 20 & 0x3FF) - (int16_t)v;
    last.pkt = p;
    last.head_at = at;
    last.z = a >> 32 << 32;
    last.ok = 1;
}

#ifndef HLE_VITA
static int check = -1;
static unsigned long n_same, n_diff, n_slow;
#endif

HLE_FN(mmx_tile)
{
    static int off = -1;
    if (off < 0) { const char *e = hle_cfg_get("bm_tiles"); off = e && *e == '0'; }
    uint32_t ra = (uint32_t)c->r[31].d[0];
    if ((ra != OPEN_RA && ra != CLOSE_RA) || off) { last.ok = 0; fn_0012fc30__guest(c); return; }
    uint32_t sp = (uint32_t)c->r[29].d[0], gp = (uint32_t)c->r[28].d[0], k[NKEY];
    key_of(c, sp, k);
    uint32_t p = gw(gp - 31664u);
    Regs r;
    if (last.ok && p == last.pkt + PKT && gw(last.head_at) == last.pkt && p + 2 * PKT <= HLE_RAM_SIZE &&
        !memcmp(k, last.key, sizeof k) && regs_of(c, sp, &r)) {
        uint8_t made[PKT], *d = hle_ram + p;
#ifndef HLE_VITA
        if (check < 0) { const char *e = hle_cfg_get("bm_tiles_check"); check = e && *e == '1'; }
        if (check) d = made;
#endif
        (void)made;
        const uint8_t *s = hle_ram + last.pkt;
        uint32_t h0 = 0x20000009u;
        memcpy(d, &h0, 4);
        memcpy(d + 4, &last.pkt, 4);
        memcpy(d + 16, s + 16, PKT - 16);
        p8(d + 80, r.uv0);
        p8(d + 96, r.xy0 | last.z);
        p8(d + 112, r.uv1);
        p8(d + 128, r.xy1 | last.z);
#ifndef HLE_VITA
        if (check) {                                                 /* side by side with the original */
            fn_0012fc30__guest(c);
            const uint8_t *o = hle_ram + p;
            if (gw(gp - 31664u) == p + PKT && gw(last.head_at) == p && !memcmp(o, d, 8) && !memcmp(o + 16, d + 16, PKT - 16) && !c->r[2].d[0]) n_same++;
            else if (n_diff++ < 10) LOG("tiles: DIFFERENT at %08x\n", p);
            if (!((n_same + n_diff) % 4000)) LOG("tiles: %lu the same, %lu different, %lu by the original\n", n_same, n_diff, n_slow);
            last.pkt = p;
            return;
        }
#endif
        p4(last.head_at, p);
        p4(gp - 31664u, p + PKT);
        last.pkt = p;
        c->r[2].d[0] = 0;
        return;
    }
#ifndef HLE_VITA
    n_slow++;
#endif
    uint32_t u = (uint32_t)c->r[11].d[0], v = gw(sp), old = k[9] <= 64u ? gw(0x0038d104u + 16u * k[9]) : 0;
    last.ok = 0;
    fn_0012fc30__guest(c);
    learn(c, sp, k, u, v, p, old, gp);
}
