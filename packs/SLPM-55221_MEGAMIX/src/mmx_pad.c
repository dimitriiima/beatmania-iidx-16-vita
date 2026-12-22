/* mmx_pad.c - MEGAMIX-RETRY: START + SELECT and Quick Retry on the Vita's buttons (called by hle_pad_vita.c).
 *
 * In a song START + SELECT belongs to the game (held 0.8 s = leave the song), so the Vita menu stays closed there.
 * Quick Retry (FREE only) wants both buttons released and then START or SELECT alone within the 20 frames between the
 * abort and the end of its fade. Here it is enough to let go of ONE of them after the abort: START kept = retry with a
 * new RANDOM, SELECT kept = the same arrangement. The game sees what it asks for: nothing, then that button. */
#include "hle.h"
#define GP 0x2b4bf0u
int hle_pack_in_result(void);
int hle_pack_in_song(void)
{
    uint32_t phase = gw(0x2ad534);                         /* 3..4 READY, 5 playing, 6..7 the end; 9 = over */
    return (phase >= 3 && phase <= 7) || hle_pack_in_result();
}
uint16_t hle_pack_pad_retry(uint16_t m)
{
    static uint64_t f0;                                    /* the frame from which one button was held alone */
    static uint16_t alone;
    static int on;
    const uint16_t both = 0x0009;                          /* SELECT 0001, START 0008 */
    if (gw(GP - 32144) != 4 || gw(0x2ad534) != 5 || !gb(GP - 30152)) { on = 0; alone = 0; return m; }
    uint16_t k = m & both;
    if (!on) { if (k != both) return m; on = 1; }          /* only from the hold that left the song */
    if (!k) { on = 2; alone = 0; return m; }               /* both let go: a tap from here on counts at once */
    if (on == 2) return m;
    if (k == both) { alone = 0; return m & (uint16_t)~both; }
    if (alone != k) { alone = k; f0 = hle_frame; }
    /* 6 frames alone: two thumbs do not let go in the same frame when no retry is wanted */
    return hle_frame - f0 < 6 ? (uint16_t)(m & ~both) : m;
}

/* The CONTINUE / MUSIC SELECT / MENU / EXIT panel after a FREE song. SELECT held while CONTINUE is chosen = the same
 * RANDOM again. On the Vita SELECT is also the modifier of the button map (SELECT + circle = R3, + d-pad = the right
 * stick), so with it held neither the d-pad nor circle reached the game: on this panel every button is only itself,
 * and START + SELECT is not the Vita menu's. */
void fn_007ddbc8__guest(R5900Ctx *c);
static uint64_t panel_f;
static int panel_on;
HLE_FN(mmx_result_choice)
{
    fn_007ddbc8__guest(c);
    panel_f = hle_frame;
    if (!panel_on) LOG("pack: MEGAMIX-RETRY: result panel, the buttons without the SELECT modifier\n");
    panel_on = 1;
    if (gw(0x7fadb4 + 0x6c) == 2) { static int said; if (said++ < 8) LOG("pack: MEGAMIX-RETRY: CONTINUE with SELECT: the same arrangement\n"); }
}
int hle_pack_in_result(void)
{
    if (panel_on && hle_frame - panel_f > 4) panel_on = 0;
    return panel_on;
}
uint16_t hle_pack_pad_plain(uint32_t b)                    /* Vita (= PSP) button bits -> PS2 bits: L / R = L1 / R1 */
{
    return (uint16_t)((b & 0xF0F9u) | (b & 0x100u ? 0x0400u : 0) | (b & 0x200u ? 0x0800u : 0));
}
