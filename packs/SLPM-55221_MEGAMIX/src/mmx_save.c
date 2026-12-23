/* mmx_save.c - MEGAMIX-FASTSAVE: the profile's save after a song, without the slow frames.
 *
 * The mod reads both copies of the profile, checks them, builds the new one, writes it and reads it back: 127 frames, 20 of
 * them of 80..220 ms on the Vita (2.5 s), nearly all of it in byte loops of the translated code. Here in native code, with the
 * same results in the same places:
 *   fn_007ec048 / 007ee910 (crc, p, n), fn_007ec0b8 / 007ee980 (p, n), fn_00169040 (the game's own): CRC-32
 *   fn_007eea00 mp_pack, fn_007eee28 mp_unpack: the profile's pages (LZ4 blocks of at most 16 KB)
 *   fn_007f2118 guard_page: a page read back and compared
 * What is not plainly inside the RAM, or does not end well, goes to the original. ps2rc.cfg: bm_fastsave=0 = the original code. The steps of a save
 * share the frames in mmx_settings.c, steps(). */
#include <stdint.h>
#include <string.h>
#include "hle.h"
#include "hle_cfg.h"

void fn_007ec048__guest(R5900Ctx *c);
void fn_007ec0b8__guest(R5900Ctx *c);
void fn_007ee910__guest(R5900Ctx *c);
void fn_007ee980__guest(R5900Ctx *c);
void fn_00169040__guest(R5900Ctx *c);
void fn_007eea00__guest(R5900Ctx *c);
void fn_007eee28__guest(R5900Ctx *c);
void fn_007f2118__guest(R5900Ctx *c);
void fn_007f34e8(R5900Ctx *c);

static uint32_t tab[8][256];
static int mode = -1;                        /* 0: off (or the tables of the image are others) */
static int on(void)
{
    if (mode >= 0) return mode;
    const char *v = hle_cfg_get("bm_fastsave");
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t x = i;
        for (int k = 0; k < 8; k++) x = x >> 1 ^ (x & 1 ? 0xEDB88320u : 0);
        tab[0][i] = x;
    }
    for (uint32_t i = 0; i < 256; i++) for (int t = 1; t < 8; t++) tab[t][i] = tab[t - 1][i] >> 8 ^ tab[0][tab[t - 1][i] & 0xFF];
    int ok = 1;
    for (uint32_t i = 0; i < 16; i++) ok &= gw(0x7f5878u + 4 * i) == tab[0][i * 16] && gw(0x7f58c4u + 4 * i) == tab[0][i * 16];
    for (uint32_t i = 0; i < 256; i++) ok &= gw(0x266740u + 4 * i) == tab[0][i];
    if (!ok) LOG("save: this image has other CRC tables - the original code is used\n");
    mode = ok && !(v && *v == '0');
    return mode;
}
static uint8_t *ram(uint32_t a, uint32_t n)  /* n bytes at a, NULL when not plainly inside the RAM */
{
    uint32_t o = a & 0x1FFFFFFFu;
    return (a & 0x70000000u) != 0x70000000u && o < HLE_RAM_SIZE && n <= HLE_RAM_SIZE - o ? hle_ram + o : NULL;
}
static uint32_t crc(uint32_t x, const uint8_t *p, uint32_t n)
{
    for (; n >= 8; n -= 8, p += 8) {
        uint32_t a, b;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= x;
        x = tab[7][a & 0xFF] ^ tab[6][a >> 8 & 0xFF] ^ tab[5][a >> 16 & 0xFF] ^ tab[4][a >> 24] ^ tab[3][b & 0xFF] ^
            tab[2][b >> 8 & 0xFF] ^ tab[1][b >> 16 & 0xFF] ^ tab[0][b >> 24];
    }
    for (; n; n--) x = x >> 8 ^ tab[0][(x ^ *p++) & 0xFF];
    return x;
}
static void crc_part(R5900Ctx *c, void (*guest)(R5900Ctx *))
{
    uint32_t n = ARG(2);
    const uint8_t *p = ram(ARG(1), n);
    if (!on() || !p) { guest(c); return; }
    RET(crc(ARG(0), p, n));
}
static void crc_whole(R5900Ctx *c, void (*guest)(R5900Ctx *))
{
    uint32_t n = ARG(1);
    const uint8_t *p = ram(ARG(0), n);
    if (!on() || !p) { guest(c); return; }
    RET(n ? ~crc(0xFFFFFFFFu, p, n) : 0);
}
HLE_FN(mmx_cp_crc)      { crc_part(c, fn_007ec048__guest); }
HLE_FN(mmx_mp_crc)      { crc_part(c, fn_007ee910__guest); }
HLE_FN(mmx_cp_crc_full) { crc_whole(c, fn_007ec0b8__guest); }
HLE_FN(mmx_mp_crc_full) { crc_whole(c, fn_007ee980__guest); }
HLE_FN(mmx_game_crc)                         /* obj: +4 the block (its first word = the CRC of the rest), +8 bytes of the rest */
{
    const uint8_t *o = ram(ARG(0), 12);
    uint32_t at, n;
    uint8_t *p = NULL;
    if (o && on()) {
        memcpy(&at, o + 4, 4);
        memcpy(&n, o + 8, 4);
        if ((int32_t)n > 0 && n < HLE_RAM_SIZE && !(at & 3)) p = ram(at, n + 4);
    }
    if (!p) { fn_00169040__guest(c); return; }
    n = ~crc(0xFFFFFFFFu, p + 4, n);
    memcpy(p, &n, 4);
}

/* ------------------------------------------------------------------ LZ4 blocks */
static int lz_len(const uint8_t *s, uint32_t n, uint32_t *i, uint32_t cap, uint32_t *len)
{
    uint8_t b;
    do {
        if (*i >= n) return 0;
        b = s[(*i)++];
        *len += b;
        if (*len > cap) return 0;
    } while (b == 255);
    return 1;
}
static int unpack(const uint8_t *s, uint32_t n, uint8_t *d, uint32_t cap)    /* 1 = all well: exactly cap bytes */
{
    uint32_t i = 0, o = 0, last = 0;
    int first = 1;
    while (i < n) {
        uint32_t t = s[i++], lit = t >> 4, ml = (t & 15) + 4;
        if (lit == 15 && !lz_len(s, n, &i, cap, &lit)) return 0;
        if (lit > n - i || lit > cap - o) return 0;
        memcpy(d + o, s + i, lit);
        o += lit;
        i += lit;
        if (i == n) return o == cap && (first || (lit >= 5 && last + 12 <= cap));   /* last: where the last match began */
        if (n - i < 2) return 0;
        uint32_t off = s[i] | (uint32_t)s[i + 1] << 8;
        i += 2;
        if (!off || off > o) return 0;
        if (ml == 19 && !lz_len(s, n, &i, cap, &ml)) return 0;
        if (ml > cap - o) return 0;
        last = o;
        first = 0;
        if (off >= ml) memcpy(d + o, d + o - off, ml);
        else for (uint32_t k = 0; k < ml; k++) d[o + k] = d[o - off + k];
        o += ml;
    }
    return 0;
}
HLE_FN(mmx_mp_unpack)                        /* (packed, bytes, out, size) -> 0 = well */
{
    uint32_t n = ARG(1), cap = ARG(3);
    const uint8_t *s = ram(ARG(0), n);
    uint8_t *d = ram(ARG(2), cap);
    if (!on() || !s || !d || !n || cap > 16384 || n > 65536 || (s < d + cap && d < s + n) || !unpack(s, n, d, cap)) {
        fn_007eee28__guest(c);
        return;
    }
    RET(0);
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *put_len(uint8_t *o, const uint8_t *e, uint32_t v)              /* NULL: no room */
{
    for (; v >= 255; v -= 255) { if (o == e) return NULL; *o++ = 255; }
    if (o == e) return NULL;
    *o++ = (uint8_t)v;
    return o;
}
/* as the runtime's: one candidate per hash of 4 bytes, the last 5 bytes and matches from the last 12 on as literals */
static uint32_t pack(const uint8_t *s, uint32_t n, uint8_t *d, uint32_t cap, uint8_t *table)
{
    uint8_t *o = d, *const e = d + cap;
    uint32_t pos = 0, anchor = 0;
    memset(table, 0xFF, 8192);
    while (n >= 12 && pos + 12 <= n) {
        uint8_t *slot = table + (rd32(s + pos) * 0x9E3779B1u >> 19 & 0x1FFEu);
        uint32_t cand = slot[0] | (uint32_t)slot[1] << 8;
        slot[0] = (uint8_t)pos;
        slot[1] = (uint8_t)(pos >> 8);
        if (cand == 0xFFFF || rd32(s + cand) != rd32(s + pos)) { pos++; continue; }
        uint32_t ml = 4, end = n - 5 - pos;                                   /* the longest that the match may be */
        while (ml < end && s[cand + ml] == s[pos + ml]) ml++;
        uint32_t lit = pos - anchor;
        if (o >= e) return 0;
        *o++ = (uint8_t)((lit < 15 ? lit : 15) << 4 | (ml - 4 < 15 ? ml - 4 : 15));
        if (lit >= 15 && !(o = put_len(o, e, lit - 15))) return 0;
        if ((uint32_t)(e - o) < lit) return 0;
        memcpy(o, s + anchor, lit);
        o += lit;
        if (e - o < 2) return 0;
        *o++ = (uint8_t)(pos - cand);
        *o++ = (uint8_t)((pos - cand) >> 8);
        if (ml >= 19 && !(o = put_len(o, e, ml - 19))) return 0;
        pos += ml;
        anchor = pos;
    }
    uint32_t lit = n - anchor;
    if (o >= e) return 0;
    *o++ = (uint8_t)((lit < 15 ? lit : 15) << 4);
    if (lit >= 15 && !(o = put_len(o, e, lit - 15))) return 0;
    if ((uint32_t)(e - o) < lit) return 0;
    memcpy(o, s + anchor, lit);
    return (uint32_t)(o + lit - d);
}
HLE_FN(mmx_mp_pack)                          /* (data, bytes, out, room, 8 KB of work) -> packed bytes, 0 = no room */
{
    uint32_t n = ARG(1), cap = ARG(3), at = (uint32_t)c->r[8].d[0], r = 0;
    const uint8_t *s = ram(ARG(0), n);
    uint8_t *d = ram(ARG(2), cap), *t = ram(at, 8192);
    if (on() && s && d && t && n <= 16384 && cap <= 65536 && !(at & 1) && !(s < d + cap && d < s + n) && !(t < d + cap && d < t + 8192) &&
        !(s < t + 8192 && t < s + n))
        r = pack(s, n, d, cap, t);
    if (!r) { fn_007eea00__guest(c); return; }
    RET(r);
}

/* guard_page(tx, -, record, page, data, bytes): the page is read back (the function at *(tx + 12) + 8) and must be data */
HLE_FN(mmx_guard_page)
{
    uint32_t tx = ARG(0), rec = ARG(2), page = ARG(3), data = (uint32_t)c->r[8].d[0], n = (uint32_t)c->r[9].d[0];
    if (!on() || !ram(tx, 1312) || (tx & 7) || !ram(data, n) || !gw(tx + 1308) || !ram(gw(tx + 20), 16384u + n)) { fn_007f2118__guest(c); return; }
    uint32_t back = gw(tx + 20) + 16384u, io = gw(tx + 12);
    uint64_t sp = c->r[29].d[0], ra = c->r[31].d[0], where;
    memcpy(&where, hle_ram + (tx & 0x1FFFFFFFu) + 1168, 8);
    c->r[29].d[0] = (uint64_t)(int64_t)(int32_t)((uint32_t)sp - 48u);
    c->r[4].d[0] = (uint64_t)(int64_t)(int32_t)gw(io);
    c->r[5].d[0] = where;
    c->r[6].d[0] = (uint64_t)(int64_t)(int32_t)page;
    c->r[7].d[0] = (uint64_t)(int64_t)(int32_t)back;
    c->r[8].d[0] = (uint64_t)(int64_t)(int32_t)n;
    c->r[31].d[0] = 0x007f2178u;
    rc_dispatch(c, gw(io + 8));
    int r = 0;
    if ((uint32_t)c->r[2].d[0]) r = -5;
    else if (n && memcmp(ram(data, n), ram(gw(tx + 20) + 16384u, n), n)) {
        uint32_t zero = 0;
        memcpy(ram(tx + 1296, 4), &zero, 4);
        r = -6;
        if (gw(tx + 1280) != 2) {
            c->r[4].d[0] = (uint64_t)(int64_t)(int32_t)rec;
            c->r[31].d[0] = 0x007f21e8u;
            fn_007f34e8(c);
            if ((uint32_t)c->r[2].d[0]) r = 0;
        }
    }
    c->r[29].d[0] = sp;
    c->r[31].d[0] = ra;
    RET(r);
}
