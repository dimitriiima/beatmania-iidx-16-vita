/* mmx_sounds.c - MEGAMIX-SOUNDS: the game's two loops that undo the scrambling of its sound data, in native code.
 *
 *   fn_00140090(bank)       a song's key sounds, once when the song loads (2 MB and more): on the Vita the translated
 *                           loop stopped the game for 0.13 s
 *   fn_0013df80(p, size)    the music stream, a piece at a time during the song: 11 ms every few seconds
 * Both change bytes 0 and 2 of every 16-byte ADPCM block.
 *
 * MEGAMIX-SNDCOPY: and its two copy loops, one byte at a time from the last to the first (a screen's sounds: 2..3 MB, 0.1 s):
 *   fn_00140840(dst, src, n)      returns dst
 *   fn_00140120(src, n, bank)     the first n (at most 32 KB) bytes of a bank to 0x757600 + bank * 32 KB; returns 0, -1 = too long */
#include <string.h>
#include "hle.h"

void fn_00140090__guest(R5900Ctx *c);
void fn_0013df80__guest(R5900Ctx *c);
void fn_00140840__guest(R5900Ctx *c);
void fn_00140120__guest(R5900Ctx *c);

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static void undo(uint8_t *p, uint32_t size, uint8_t add)      /* byte 0 inverted, byte 2 + add, of each block begun before size */
{
    uint32_t n = (size + 15u) / 16u;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint8x16_t x = vreinterpretq_u8_u32(vsetq_lane_u32(0xFFu, vdupq_n_u32(0), 0));
    const uint8x16_t a = vreinterpretq_u8_u32(vsetq_lane_u32((uint32_t)add << 16, vdupq_n_u32(0), 0));
    for (; n >= 4; n -= 4, p += 64) {
        __builtin_prefetch(p + 256, 1);
        __builtin_prefetch(p + 288, 1);
        for (int k = 0; k < 64; k += 16) vst1q_u8(p + k, vaddq_u8(veorq_u8(vld1q_u8(p + k), x), a));
    }
#endif
    for (; n; n--, p += 16) { p[0] = (uint8_t)~p[0]; p[2] = (uint8_t)(p[2] + add); }
}
static uint8_t *area(uint32_t a, uint32_t size)               /* the blocks at a, NULL when not plainly inside the RAM */
{
    uint32_t o = a & 0x1FFFFFFFu, n = (size + 15u) & ~15u;
    return size < HLE_RAM_SIZE && o < HLE_RAM_SIZE && n <= HLE_RAM_SIZE - o ? hle_ram + o : NULL;
}

HLE_FN(mmx_sounds_bank)
{
    uint32_t h = ARG(0), w[3];
    const uint8_t *b = area(h, 16);
    if (b) {
        memcpy(w, b, 12);                                      /* index entries, bytes of sound, flags (1 = scrambled) */
        uint8_t *p = area(h + 16u + w[0] * 16u, w[1]);
        if (p) {
            if (!(w[2] & 1)) { RET(-1); return; }
            undo(p, w[1], 36);
            w[2] &= ~1u;
            memcpy(hle_ram + (h & 0x1FFFFFFFu) + 8, &w[2], 4);
            RET(0);
            return;
        }
    }
    fn_00140090__guest(c);
}
HLE_FN(mmx_sounds_stream)
{
    int32_t size = (int32_t)ARG(1);
    uint8_t *p = size > 0 ? area(ARG(0), (uint32_t)size) : NULL;
    if (size > 0 && !p) { fn_0013df80__guest(c); return; }
    if (p) undo(p, (uint32_t)size, 2);
    RET(1);
}

/* the copy from the last byte to the first: 0 = not plainly inside the RAM, or the source would be overwritten before it is read */
static int copy_down(uint32_t dst, uint32_t src, uint32_t n)
{
    uint8_t *d = area(dst, n), *q = area(src, n);
    if (!d || !q || (d < q && d + n > q)) return 0;
    memmove(d, q, n);
    return 1;
}
HLE_FN(mmx_sounds_copy)
{
    int32_t n = (int32_t)ARG(2);
    if (n > 0 && !copy_down(ARG(0), ARG(1), (uint32_t)n)) { fn_00140840__guest(c); return; }
    RET(ARG(0));
}
HLE_FN(mmx_sounds_head)
{
    int32_t n = (int32_t)ARG(1);
    if (n > 0x8000) { RET(-1); return; }
    if (n > 0 && !copy_down(0x757600u + (ARG(2) << 15), ARG(0), (uint32_t)n)) { fn_00140120__guest(c); return; }
    RET(0);
}

/* MEGAMIX-SNDROOM: the sound area (0x708000 bytes, *GP-31620) after a song. The game asks for it before the song's pictures are
 * unloaded; the MEGAMIX runtime frees the animations first, but only the ones it had to load in pieces. A song with a big one in
 * one piece (Attack No.3: 5.5 + 4.2 MB) left no room: the area was at address 0, the result's sounds were read over the game's own
 * variables and the screen stayed black. Here: when the game gets nothing, the biggest container goes (the unload that follows
 * would drop it anyway; the runtime's own function, and the slot is cleared as the runtime does) and the game asks again. */
void fn_0013a420__guest(R5900Ctx *c);
void rc_dispatch(R5900Ctx *c, uint32_t a);
#define SND_AREA 0x2AD06Cu
static uint32_t heap_bytes(uint32_t p)                     /* the size of an allocation, 0 when p is not one */
{
    uint32_t obj = gw(0x2AD000), head = obj && obj < HLE_RAM_SIZE - 16 ? gw(obj + 8) : 0, a = head + 0x48;
    if (!head || head >= HLE_RAM_SIZE - 0x100) return 0;
    for (int n = 0; a && a < HLE_RAM_SIZE - 24 && n < 4096; n++, a = gw(a + 8)) if (gw(a) == p && gw(a + 4)) return gw(a + 4);
    return 0;
}
HLE_FN(mmx_sound_room)
{
    uint32_t big = ARG(0), jal = gw(0x135830), n = gw(0x2AD030);
    uint64_t ra = c->r[31].d[0];
    fn_0013a420__guest(c);
    if (big || jal >> 26 != 3) return;
    for (int k = 0; k < 8 && !gw(SND_AREA); k++) {
        uint32_t best = 0, size = 0;
        for (uint32_t i = 0; i < n && i < 64; i++) {
            uint32_t e = 0x34AA80u + i * 0x228u, b = gw(e), s = b ? heap_bytes(b) : 0;
            if (s > size) { size = s; best = e; }
        }
        if (!best) break;
        LOG("pack: MEGAMIX-SNDROOM: no room for the sounds after the song: container %u (%u KB) unloaded first\n", gw(best + 0x210), size >> 10);
        c->r[4].d[0] = (uint64_t)(int64_t)(int32_t)gw(best);
        rc_dispatch(c, (jal & 0x3FFFFFFu) << 2);
        for (int i = 0; i < 4; i++) sw_(best + 4 * i, 0);
        sw_(best + 0x214, 0);
        sw_(best + 0x218, 0);
        c->r[4].d[0] = 0;
        fn_0013a420__guest(c);
    }
    c->r[31].d[0] = ra;
    if (!gw(SND_AREA)) LOG("pack: MEGAMIX-SNDROOM: still no room for the sounds\n");
}
