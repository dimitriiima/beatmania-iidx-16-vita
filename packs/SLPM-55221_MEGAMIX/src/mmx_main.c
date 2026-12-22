/* mmx_main.c - EMPRESS MEGAMIX on PS2RC (MEGAMIX-PACK).
 *
 * The MEGAMIX runtime wraps nine libmc entry points (songdb.S PROFILE_PORT): the first two words of each become
 * `j profile_mc_*`; the wrapper remaps the card port, runs the two displaced words (the function's own
 * `addiu sp, sp, -N` and one harmless word) and continues at entry + 8. The core HLE implements these functions
 * whole, so this pack hooks the continuation (entry + 8): undo the frame the displaced `addiu` opened, then run the
 * core's implementation with the (remapped) arguments. */
#include "hle.h"

/* MEGAMIX-ESCAPE: where a hook that gives up the call it is in wants its caller to go on (translated code) */
uint32_t mmx_escape;

#define MC_MID(name, core, frame)                                                                    \
    void hle_fn_##core(R5900Ctx *c);                                                                 \
    HLE_FN(name) { c->r[29].d[0] = (uint64_t)(int64_t)(int32_t)((uint32_t)c->r[29].d[0] + (frame)); \
                   hle_fn_##core(c); }

MC_MID(mmx_mc_open, sceMcOpen, 0x90)              /* 0011ec68: addiu sp, -0x90 ; lui v0, 0x2b      -> 0011ec70 */
MC_MID(mmx_mc_info, sceMcGetInfo, 0xa0)           /* 0011f3c8: addiu sp, -0xa0 ; sd s6, 0x70(sp)   -> 0011f3d0 */
MC_MID(mmx_mc_dir, sceMcGetDir, 0xa0)             /* 0011f5b8: addiu sp, -0xa0 ; lui v0, 0x2b      -> 0011f5c0 */
MC_MID(mmx_mc_format, sceMcFormat, 0x60)          /* 0011f8d8: addiu sp, -0x60 ; lui v0, 0x2b      -> 0011f8e0 */
MC_MID(mmx_mc_delete, sceMcDelete, 0x80)          /* 0011f9a8: addiu sp, -0x80 ; lui v0, 0x2b      -> 0011f9b0 */
MC_MID(mmx_mc_setinfo, sceMcSetFileInfo, 0xa0)    /* 0011fb88: addiu sp, -0xa0 ; lui v0, 0x2b      -> 0011fb90 */
MC_MID(mmx_mc_rename, sceMcRename, 0x90)          /* 0011fd58: addiu sp, -0x90 ; lui v0, 0x2b      -> 0011fd60 */
MC_MID(mmx_mc_unformat, sceMcUnformat, 0x60)      /* 0011feb0: addiu sp, -0x60 ; lui v0, 0x2b      -> 0011feb8 */
MC_MID(mmx_mc_space, sceMcGetEntSpace, 0x70)      /* 0011ff80: addiu sp, -0x70 ; lui v0, 0x2b      -> 0011ff88 */
