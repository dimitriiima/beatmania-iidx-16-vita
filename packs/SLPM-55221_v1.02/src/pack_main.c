/* pack_main.c - the game pack's side of the HLE interface (hle/core/hle.h, "the game pack's interface").
 *
 * Every function here is optional: the core has empty defaults. Add only what the game needs, and list this
 * directory in pack.toml [build] sources = ["src"]. Hooks of the game's own functions are defined by name:
 *     HLE_FN(MyFunction) { ... GUEST_FN(MyFunction)(c); ... }      (MyFunction bound in hooks.def)
 */
#include <stdio.h>
#include <string.h>
#include "hle.h"

/* boot, after the IOP: the pack's modules (renderer boundary, tunables), its code-overlay table:
 *     rc_overlay_lookup[id] = ov<id>_rc_lookup; rc_overlay_lo / rc_overlay_hi = the overlay window */
void gsge_init(void);     /* GSGE (aplicar_renderizador.py): src/gs_ge.c */
void gsge_report(void);
void hle_pack_boot_init(void)
{
    gsge_init();          /* GSGE: the GE renderer */
}

/* end of run: the pack's report lines */
void hle_pack_report(void)
{
    gsge_report();        /* GSGE */
}

/* the game's IOP-side services (SIF RPC servers): hle_rpc_register(server_id, handler) */
/* EXPERIMENT rpc0573: the game's own IOP servers 0x05730573 / 0x05730574 (fn_00146110 binds them; module not
   identified yet). Logging responder: every call is answered with a zeroed receive buffer. NOT the real service. */
static int rpc0573_calls;

static int rpc0573(R5900Ctx *c, uint32_t id, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize,
                   uint32_t recv, uint32_t rsize)
{
    (void)c;
    if (rpc0573_calls++ < 40) {
        char b[160];
        int n = 0;
        for (uint32_t i = 0; i < ssize && i < 32 && n < (int)sizeof b - 10; i += 4)
            n += snprintf(b + n, sizeof b - n, " %08x", send ? gw(send + i) : 0);
        LOG("pack: EXPERIMENT rpc %08x fno %u mode %u send %08x/%u [%s ] recv %08x/%u -> zeros\n", id, fno, mode,
            send, ssize, b, recv, rsize);
    }
    if (recv && rsize) memset(gptr(recv, rsize), 0, rsize);
    return 0;
}

static int rpc_05730573(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                        uint32_t rsize)
{
    return rpc0573(c, 0x05730573u, fno, mode, send, ssize, recv, rsize);
}

static int rpc_05730574(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                        uint32_t rsize)
{
    return rpc0573(c, 0x05730574u, fno, mode, send, ssize, recv, rsize);
}

/* EXPERIMENT rpc0000: calls through a client descriptor never bound (server id 0) - here the second sound server
   0x05730573, bound by the game only while its first asynchronous call is busy. a0 = the client descriptor. */
static int rpc_unbound(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                       uint32_t rsize)
{
    static int n;
    if (n++ < 40)
        LOG("pack: EXPERIMENT rpc0000 unbound client cd %08x:\n", (uint32_t)c->r[4].d[0]);
    return rpc0573(c, 0, fno, mode, send, ssize, recv, rsize);
}

/* CDVD-NCMD: the IOP cdvdfsv N-command server (SIF RPC 0x80000595) - libcdvd sceCdRead (fno 1) / sceCdDvdRead
   (fno 3) read sectors into EE memory; seek / standby / stop / pause (5..8) are accepted. Served synchronously from
   the data folder's disc files (hle_disc_read_lsn, LSNs of discmap.txt). */
static uint64_t ncmd_reads, ncmd_sectors;

/* CDVD-STREAM (aplicar_cdvd_stream.py): libcdvd's CD streaming (sceCdStInit/Start/Seek/Read/Stat/Stop/Pause/
   Resume, the IOP's CDVDSTM) - N-command fno 9. Request {u32 lbn, u32 sectors, u32 ee_buf, u32 cmd, u8 mode[3]},
   reply one word: the result (a read: sectors | error << 16). Served synchronously from the disc files. */
static uint32_t st_pos, st_bufmax = 0x80, st_on;
static uint64_t st_reads, st_sectors, st_calls;

static int cdvd_stream(uint32_t send, uint32_t recv, uint32_t rsize)
{
    uint32_t lbn = gw(send), n = gw(send + 4), buf = gw(send + 8), cmd = gw(send + 12), r = 1;
    st_calls++;
    switch (cmd) {
    case 5:                                                 /* init(bufmax, bankmax, iop buffer) */
        if (lbn) st_bufmax = lbn;
        LOG("pack: cdvd stream init bufmax %u bankmax %u iop buffer %08x\n", lbn, n, buf);
        break;
    case 1: case 4: case 9:                                 /* start(lbn) / seek(lbn) / seekF(lbn) */
        if (st_reads < 64 || cmd == 1)
            LOG("pack: cdvd stream %s lbn %u file %s\n", cmd == 1 ? "start" : cmd == 4 ? "seek" : "seekF", lbn,
                hle_disc_name_of_lsn(lbn) ? hle_disc_name_of_lsn(lbn) : "?");
        st_pos = lbn;
        st_on = 1;
        break;
    case 2: {                                               /* read(sectors, ee buffer) */
        const char *name = hle_disc_name_of_lsn(st_pos);
        if (n > 0xFFFFu) n = 0xFFFFu;
        if (st_reads < 64 || (st_reads & 1023) == 0)
            LOG("pack: cdvd stream read lbn %u x %u -> %08x file %s\n", st_pos, n, buf, name ? name : "?");
        st_reads++;
        if (!n || !buf) { r = 0; break; }
        if (hle_disc_read_lsn(st_pos, n, gptr(buf, n * 2048u)) != 0) {
            LOG("pack: cdvd stream read lbn %u x %u FAILED (file %s not in the data folder?)\n", st_pos, n,
                name ? name : "?");
            r = 0x30u << 16;                                /* 0 sectors, error SCECdErREAD */
            break;
        }
        st_pos += n;
        st_sectors += n;
        r = n;
        break;
    }
    case 6:                                                 /* stat: sectors in the ring buffer */
        r = st_on ? st_bufmax : 0;
        break;
    case 3:                                                 /* stop */
        st_on = 0;
        break;
    case 7: case 8:                                         /* pause / resume */
        break;
    default:
        if (st_calls < 64) LOG("pack: cdvd stream command %u not known - answered 0\n", cmd);
        r = 0;
        break;
    }
    if (recv && rsize >= 4) memcpy(gptr(recv, 4), &r, 4);
    return 0;
}

static int rpc_cdvd_ncmd(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                         uint32_t rsize)
{
    (void)c; (void)mode;
    if (recv && rsize) memset(gptr(recv, rsize), 0, rsize);
    if (fno == 1 || fno == 3) {
        uint32_t lsn = gw(send), n = gw(send + 4), buf = gw(send + 8), md = gw(send + 12);
        uint32_t pattern = (md >> 16) & 0xFF;
        const char *name = hle_disc_name_of_lsn(lsn);
        if (ncmd_reads < 64 || (ncmd_reads & 1023) == 0)
            LOG("pack: cdvd %s lsn %u x %u -> %08x (mode %08x) file %s\n", fno == 1 ? "sceCdRead" : "sceCdDvdRead",
                lsn, n, buf, md, name ? name : "?");
        ncmd_reads++;
        ncmd_sectors += n;
        if (pattern != 0) {
            LOG("pack: cdvd read with datapattern %u (sector size other than 2048) - not served\n", pattern);
            return 0;
        }
        if (n && buf && hle_disc_read_lsn(lsn, n, gptr(buf, n * 2048u)) != 0)
            LOG("pack: cdvd read lsn %u x %u FAILED (file %s not in the data folder?)\n", lsn, n, name ? name : "?");
        return 0;
    }
    if (fno == 9) return cdvd_stream(send, recv, rsize);   /* CDVD-STREAM: sceCdSt* (see above) */
    if (fno >= 5 && fno <= 8) return 0;                      /* seek / standby / stop / pause */
    {
        static unsigned unimpl[32];
        if (unimpl[fno & 31]++ < 16)
            LOG("pack: cdvd N-command fno %u (send %08x/%u) not implemented - answered with zeros\n", fno,
                send, ssize);
    }
    return 0;
}

/* CDVD-SCMD: the IOP cdvdfsv S-command server (SIF RPC 0x80000593) - libcdvd's quick queries.
   fno 3 sceCdGetDiskType -> 0x14 (PS2 DVD); fno 4 sceCdGetError -> 0 (no error: HLE reads never fail half-way). */
static int rpc_cdvd_scmd(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                         uint32_t rsize)
{
    static int logged;
    (void)c; (void)mode;
    if (recv && rsize) memset(gptr(recv, rsize), 0, rsize);
    switch (fno) {
    case 3:                                                  /* sceCdGetDiskType */
        if (recv && rsize >= 4) sw_(recv, 0x14);
        return 0;
    case 4:                                                  /* sceCdGetError */
        return 0;
    default:
        if (logged++ < 32)
            LOG("pack: cdvd S-command fno %u (send %08x/%u recv %08x/%u) - answered with zeros\n", fno, send, ssize,
                recv, rsize);
        return 0;
    }
}


/* SND-IOP (aplicar_som.py): the game's own sound driver (src/snd_bm.c) serves 0x05730573 / 0x05730574; when it is
   not running (cfg snd=0, no memory, start failed) the EXPERIMENT zeroed replies above stay as the fallback */
int sndbm_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize);
void sndbm_sync(void);
void sndbm_report(void);
static int snd_0573(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                    uint32_t rsize)
{
    if (sndbm_rpc(0x05730573u, fno, send, ssize, recv, rsize) == 0) return 0;
    return rpc0573(c, 0x05730573u, fno, mode, send, ssize, recv, rsize);
}
static int snd_0574(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                    uint32_t rsize)
{
    if (sndbm_rpc(0x05730574u, fno, send, ssize, recv, rsize) == 0) return 0;
    return rpc0573(c, 0x05730574u, fno, mode, send, ssize, recv, rsize);
}
static int snd_unbound(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv,
                       uint32_t rsize)
{
    static int n;
    if (n++ < 8) LOG("pack: SND-IOP call through an unbound client (cd %08x) -> server 05730573\n", (uint32_t)c->r[4].d[0]);
    return snd_0573(c, fno, mode, send, ssize, recv, rsize);
}
#include "hle_prof.h"                                   /* PERF-1: PZ_SCOPE */
void hle_pack_frame_tick(void) { PZ_SCOPE(audio); sndbm_sync(); }   /* SND-IOP: the driver follows the game's virtual time (PERF-1: zone hle.audio) */

void hle_pack_iop_init(void)
{
    hle_rpc_register(0x80000593u, rpc_cdvd_scmd);           /* CDVD-SCMD (see above) */
    hle_rpc_register(0x80000595u, rpc_cdvd_ncmd);           /* CDVD-NCMD (see above) */
    hle_rpc_register(0x05730573u, snd_0573);               /* SND-IOP: the translated sound driver */
    hle_rpc_register(0x05730574u, snd_0574);
    hle_rpc_register(0, snd_unbound);
    LOG("pack: SND-IOP sound driver servers registered (05730573 / 05730574)\n");
}

void hle_pack_iop_report(void)
{
    sndbm_report();                                         /* SND-IOP */
    LOG("pack: cdvd N-command reads %llu, sectors %llu\n", (unsigned long long)ncmd_reads,
        (unsigned long long)ncmd_sectors);
    LOG("pack: cdvd stream calls %llu, reads %llu, sectors %llu\n", (unsigned long long)st_calls,   /* CDVD-STREAM */
        (unsigned long long)st_reads, (unsigned long long)st_sectors);
}

/* fn_00119048: locates a routine inside the PS2 kernel with FindAddress (two patterns) and stores its address at
   0x00236818. No kernel here: skip it and leave the address at 0 (watch whether the game later uses that word). */
HLE_FN(kernel_pattern_scan)
{
    static int n;
    if (!n++)
        LOG("pack: kernel_pattern_scan skipped (no PS2 kernel under HLE), word 00236818 stays 0\n");
    RET(0);
}

/* fn_00119710(a0 = address, a1 = value): stores a1 at a0 in kernel mode (raises Status.ERL, sw, ErrorEPC = ra,
   eret back to the caller). The callers fn_00119780 / 90 / a0 pass 0xB0001000 / 1010 / 1020 = EE Timer 2 COUNT /
   MODE / COMP. Here: the same store through the PS2RC register model, then a plain return (= the eret to ra). */
void hle_mem_write(R5900Ctx *c, uint32_t a, int size, uint64_t v);

HLE_FN(kernel_store_word)
{
    static int n;
    uint32_t a = ARG(0), v = ARG(1);
    if (n < 16) {
        n++;
        LOG("pack: kernel_store_word [%08x] <- %08x%s\n", a, v, n == 16 ? " (further stores not logged)" : "");
    }
    hle_mem_write(c, a, 4, v);
    RET(0);
}

/* ---- VU0 arithmetic helpers (aplicar_vu0.py): the VU has no inf / NaN - overflow and x / 0 give +-FLT_MAX */
#include <float.h>
#include <math.h>
static float vu_clamp(float x)
{
    if (isnan(x)) return FLT_MAX;
    if (isinf(x)) return x > 0 ? FLT_MAX : -FLT_MAX;
    return x;
}
static float vu_div(float a, float b)
{
    if (b == 0.0f) return (signbit(a) != signbit(b)) ? -FLT_MAX : FLT_MAX;
    return vu_clamp(a / b);
}
static int32_t vu_ftoi(float x)
{
    if (isnan(x)) return 0x7FFFFFFF;
    if (x >= 2147483648.0f) return 0x7FFFFFFF;
    if (x <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;                                       /* C conversion truncates toward zero, like VFTOI */
}
#define VU_VEC(a) ((float *)gptr((a), 16))

HLE_FN(sceVu0OuterProduct)                         /* v0.xyz = v1 x v2, v0.w = 0 (fn_00102690) */
{
    const float *a = VU_VEC(ARG(1)), *b = VU_VEC(ARG(2));
    float r[4] = {vu_clamp(a[1] * b[2] - b[1] * a[2]), vu_clamp(a[2] * b[0] - b[2] * a[0]),
                  vu_clamp(a[0] * b[1] - b[0] * a[1]), 0.0f};
    memcpy(VU_VEC(ARG(0)), r, 16);
}

HLE_FN(sceVu0Normalize)                            /* v0.xyz = v1.xyz / |v1.xyz|, v0.w = 0 (fn_00102770) */
{
    const float *a = VU_VEC(ARG(1));
    float len = sqrtf(vu_clamp(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]));
    float q = vu_div(1.0f, len);
    float r[4] = {vu_clamp(a[0] * q), vu_clamp(a[1] * q), vu_clamp(a[2] * q), 0.0f};
    if (len == 0.0f) r[0] = r[1] = r[2] = 0.0f;              /* 0 * FLT_MAX = 0 on the VU */
    memcpy(VU_VEC(ARG(0)), r, 16);
}

HLE_FN(sceVu0DivVector)                            /* v0.xyzw = v1.xyzw / q ($f12) (fn_00102928) */
{
    const float *a = VU_VEC(ARG(1));
    float q = vu_div(1.0f, c->fpr[12].f), r[4];
    for (int i = 0; i < 4; i++) r[i] = a[i] == 0.0f ? 0.0f : vu_clamp(a[i] * q);
    memcpy(VU_VEC(ARG(0)), r, 16);
}

HLE_FN(sceVu0DivVectorXYZ)                         /* v0.xyz = v1.xyz / q, v0.w = v1.w (fn_00102998) */
{
    const float *a = VU_VEC(ARG(1));
    float q = vu_div(1.0f, c->fpr[12].f), r[4];
    for (int i = 0; i < 3; i++) r[i] = a[i] == 0.0f ? 0.0f : vu_clamp(a[i] * q);
    r[3] = a[3];
    memcpy(VU_VEC(ARG(0)), r, 16);
}

HLE_FN(sceVu0FTOI4Vector)                          /* vftoi4: int = trunc(f * 16), saturated (fn_00102d68) */
{
    const float *a = VU_VEC(ARG(1));
    int32_t r[4];
    for (int i = 0; i < 4; i++) r[i] = vu_ftoi(a[i] * 16.0f);
    memcpy(gptr(ARG(0), 16), r, 16);
}

HLE_FN(sceVu0FTOI0Vector)                          /* vftoi0: int = trunc(f), saturated (fn_00102db8) */
{
    const float *a = VU_VEC(ARG(1));
    int32_t r[4];
    for (int i = 0; i < 4; i++) r[i] = vu_ftoi(a[i]);
    memcpy(gptr(ARG(0), 16), r, 16);
}

HLE_FN(sceVu0ITOF4Vector)                          /* vitof4: f = int / 16 (fn_00102e08) */
{
    const int32_t *a = (const int32_t *)gptr(ARG(1), 16);
    float r[4];
    for (int i = 0; i < 4; i++) r[i] = (float)a[i] / 16.0f;
    memcpy(VU_VEC(ARG(0)), r, 16);
}

HLE_FN(sceVu0ITOF0Vector)                          /* vitof0: f = int (fn_00102e58) */
{
    const int32_t *a = (const int32_t *)gptr(ARG(1), 16);
    float r[4];
    for (int i = 0; i < 4; i++) r[i] = (float)a[i];
    memcpy(VU_VEC(ARG(0)), r, 16);
}

/* MOVIE-SKIP (aplicar_pular_videos.py): libmpeg sceMpegIsEnd (0x109928) always answers 1 = the stream ended,
   so the movie decoder thread (0x133800) decodes nothing and marks the movie ended (state 3) - movies skipped */
HLE_FN(mpeg_is_end_skip)
{
    static uint32_t last;
    uint32_t mp = (uint32_t)c->r[4].d[0];
    if (mp != last) {
        last = mp;
        LOG("pack: movie skipped (sceMpegIsEnd -> 1, mpeg %08x, vtime %.2f s)\n", mp, (double)hle_vtime / EE_HZ);
    }
    RET(1);
}

/* VU0-ROT (aplicar_vu0_rot.py): sceVu0RotMatrixX/Y/Z - m0 = R(angle $f12) * m1, as libvu0's C reference:
   R = unit matrix with the 2x2 rotation, then m0[i][j] = sum_k R[k][j] * m1[i][k] (sceVu0MulMatrix(m0, R, m1)) */
static void vu0_rot_matrix(R5900Ctx *c, int axis)
{
    const float *m1 = (const float *)gptr(ARG(1), 64);
    float a = c->fpr[12].f, cs = cosf(a), sn = sinf(a);
    float w[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    if (axis == 0)      { w[1][1] = cs; w[1][2] = sn;  w[2][1] = -sn; w[2][2] = cs; }
    else if (axis == 1) { w[0][0] = cs; w[0][2] = -sn; w[2][0] = sn;  w[2][2] = cs; }
    else                { w[0][0] = cs; w[0][1] = sn;  w[1][0] = -sn; w[1][1] = cs; }
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = vu_clamp(w[0][j] * m1[i * 4 + 0] + w[1][j] * m1[i * 4 + 1] + w[2][j] * m1[i * 4 + 2] +
                                    w[3][j] * m1[i * 4 + 3]);
    memcpy(gptr(ARG(0), 64), r, 64);
}
HLE_FN(sceVu0RotMatrixX) { vu0_rot_matrix(c, 0); }    /* fn_00103068 */
HLE_FN(sceVu0RotMatrixY) { vu0_rot_matrix(c, 1); }    /* fn_00103160 */
HLE_FN(sceVu0RotMatrixZ) { vu0_rot_matrix(c, 2); }    /* fn_00102f78 */

/* BGA-SKIP (aplicar_bga.py): fn_00133d40(queue) = "the BGA's decoded-frame queue is empty" (count at +12). The BGA
   manager (fn_00131aa0) leaves state 1 (starting) for 2 (playing) only with a frame there, and the gameplay starts the
   song only with the BGA playing (fn_00132040). With the movies skipped no frame ever comes: when the movie object
   0x346980 is already ended (state +168 == 3) the queue answers "not empty" (the BGA draw skips an empty slot). */
HLE_FN(bga_queue_empty)
{
    static int logged;
    uint32_t q = ARG(0), n = gw(q + 12), mst = gw(0x00346980u + 168u);
    if (n == 0 && mst == 3) {
        if (logged++ < 4)
            LOG("pack: BGA-SKIP: no decoded frame, movie ended -> BGA 'playing' (vtime %.2f s)\n",
                (double)hle_vtime / EE_HZ);
        RET(0);
    } else {
        RET(n == 0);
    }
}

/* VU1-SKIP (aplicar_perf5.py): fn_00149400(obj) builds a VIF1 chain for VU1 (UNPACK + MSCNT, ~51 x 160 bytes per
   call) for menu items (MUSIC SELECT ~10 calls per frame, ~5-8 ms). The HLE drops VIF1 DMA data, so the packet is
   never seen; only the object fields the function writes are kept: +496..+508 (from +272 / +236) and +280 = 1.
   The packet pointer is left where it was (nothing appended). cfg bm_vu1=1: the original runs. */
#include "hle_cfg.h"
void fn_00149400__guest(R5900Ctx *c);
static void vs_sw(uint32_t a, uint32_t v) { memcpy(hle_ram + (a & (HLE_RAM_SIZE - 1)), &v, 4); }
HLE_FN(bm_vu1_packet)
{
    static int mode = -1;
    if (mode < 0) {
        const char *v = hle_cfg_get("bm_vu1");
        mode = v && *v == '1';
        LOG("pack: VU1-SKIP: menu VU1 packets %s (cfg bm_vu1=%d)\n", mode ? "built (original)" : "skipped", mode);
    }
    if (mode) { fn_00149400__guest(c); return; }
    uint32_t o = ARG(0);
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

/* LZSS-NATIVE (aplicar_perf6.py): fn_001361e0(dst, src, len) is the game's LZSS decompressor (4 KB ring on its stack,
   ring start 4078, 2-byte matches of 3..18 bytes). Screen loads decompress through it byte by byte: 260-350 ms in one
   main-loop iteration (the hitch at the start of every screen). Same bytes, in C (tested against the translated
   original: identical output and RAM, except the function's own dead stack frame). cfg bm_lzss=0: the original. */
#include "hle_cfg.h"
#include "hle_plat.h"
void fn_001361e0__guest(R5900Ctx *c);
/* native LZSS (N 4096, F 18, threshold 2, ring start 4078) = fn_001361e0(dst, src, len) */
static void lzss_native(uint8_t *ram, uint32_t m, uint32_t dst, uint32_t src, uint32_t len, uint32_t ringaddr)
{
    uint8_t buf[4096];
    memset(buf, 0, 4078);
    for (int i = 4078; i < 4096; i++) buf[i] = ram[(ringaddr + i) & m];      /* never cleared by the game: stack */
    uint32_t r = 4078, flags = 0, si = 0, di = 0;
    do {
        flags >>= 1;
        if (!(flags & 0x100)) flags = ram[(src + si++) & m] | 0xff00u;
        if (flags & 1) {
            uint8_t v = ram[(src + si++) & m];
            ram[(dst + di++) & m] = v;
            buf[r] = v; r = (r + 1) & 0xfff;
        } else {
            uint32_t b0 = ram[(src + si) & m], b1 = ram[(src + si + 1) & m];
            si += 2;
            uint32_t pos = b0 | ((b1 & 0xf0u) << 4), n = (b1 & 0xfu) + 3;
            for (uint32_t k = 0; k < n; k++) {
                uint8_t v = buf[(pos + k) & 0xfff];
                ram[(dst + di++) & m] = v;
                buf[r] = v; r = (r + 1) & 0xfff;
            }
        }
    } while (di < len);
    for (int i = 0; i < 4096; i++) ram[(ringaddr + i) & m] = buf[i];       /* the ring as the original leaves it */
}
/* LZSS (N 4096, F 18, threshold 2, ring start 4078): the output itself is the history (the ring position of output
   byte i is (4078 + i) & 0xfff); positions never written come from the ring's initial state: 0 for 0..4077, the
   uncleared stack bytes for 4078..4095. Masked fallback when a range would cross the end of RAM. */
static void lzss_fast(uint8_t *ram, uint32_t ramsize, uint32_t dst, uint32_t src, uint32_t len, uint32_t ringaddr)
{
    uint32_t m = ramsize - 1, d0 = dst & m, s0 = src & m;
    uint8_t hi[18];
    for (int i = 0; i < 18; i++) hi[i] = ram[(ringaddr + 4078 + i) & m];
    if ((uint64_t)d0 + len + 32 > ramsize || (uint64_t)s0 + len + len / 8 + 64 > ramsize) {
        lzss_native(ram, m, dst, src, len, ringaddr);
        return;
    }
    const uint8_t *in = ram + s0;
    uint8_t *out = ram + d0;
    uint32_t si = 0, di = 0, flags = 0;
    do {
        flags >>= 1;
        if (!(flags & 0x100)) flags = in[si++] | 0xff00u;
        if (flags & 1) {
            out[di++] = in[si++];
        } else {
            uint32_t b0 = in[si], b1 = in[si + 1];
            si += 2;
            uint32_t pos = b0 | ((b1 & 0xf0u) << 4), n = (b1 & 0xfu) + 3;
            uint32_t dist = ((4078u + di) - pos) & 0xfffu;
            if (!dist) dist = 4096;
            if (dist <= di) {
                const uint8_t *p = out + di - dist;
                uint8_t *q = out + di;
                for (uint32_t k = 0; k < n; k++) q[k] = p[k];
                di += n;
            } else {
                for (uint32_t k = 0; k < n; k++, di++) {
                    int32_t j = (int32_t)di - (int32_t)dist;
                    uint32_t idx = (4078u + (uint32_t)j) & 0xfffu;
                    out[di] = j >= 0 ? out[j] : idx < 4078u ? 0 : hi[idx - 4078u];
                }
            }
        }
    } while (di < len);
}

HLE_FN(bm_lzss)
{
    static int mode = -1;
    static unsigned calls;
    static double secs, bytes, win_secs, win_bytes;
    if (mode < 0) {
        const char *v = hle_cfg_get("bm_lzss");
        mode = !(v && *v == '0');
        LOG("pack: LZSS-NATIVE: decompressor %s (cfg bm_lzss=%d)\n", mode ? "native" : "translated original", mode);
    }
    double t0 = hle_host_seconds();
    uint32_t len = ARG(2);
    if (mode) lzss_fast(hle_ram, HLE_RAM_SIZE, ARG(0), ARG(1), len, (uint32_t)c->r[29].d[0] - 4272u + 144u);
    else fn_001361e0__guest(c);
    double dt = hle_host_seconds() - t0;
    calls++; secs += dt; bytes += len; win_secs += dt; win_bytes += len;
    if (win_secs >= 0.05 || calls <= 2) {
        LOG("pack: LZSS: %u calls, %.0f KB in %.1f ms (%s; total %.0f KB, %.1f ms)\n", calls, win_bytes / 1024,
            win_secs * 1e3, mode ? "native" : "original", bytes / 1024, secs * 1e3);
        win_secs = win_bytes = 0;
    }
}
