"""vu1gen.py - MEGAMIX-VU1: the game's VU1 microprograms -> C (packs/SLPM-55221_MEGAMIX/src/mmx_vu1_gen.c).

Run on the user's machine at build time (vita/build_vita_megamix.sh): the output is code translated from the game's
microcode, read from the prepared image (work/megamix/image.elf) at the MPG packets listed in the base pack's
analysis/vu_programs.json. Instruction decoding: ps2rc.vu.micro_gen_isa.

Model (as the interpreter in mmx_vu1.c, minus the pipeline): every result is visible to the next instruction (the VU
interlocks on VF data; the game's programs wait for Q with WAITQ and read the clip flags well after CLIP), the lower
instruction reads the registers before the upper one of the same instruction writes them, branches run their delay
slot, the E bit ends the program after the next instruction. MAC / status flags are not produced (the programs read
only the clip flags). Each program: int vu1x_<n>(Vu1x *s, uint32_t pc) -> the address after its end (MSCNT), or -1 if
pc is not one of its instructions.

Usage: python3 vu1gen.py image.elf vu_programs.json out.c
"""
import json
import struct
import sys

from ps2rc.vu.micro_gen_isa import decode

L = "xyzw"


def lanes(mask):
    return [i for i in range(4) if mask & (8 >> i)]


def read_programs(img_path, progs_path):
    img = open(img_path, "rb").read()
    # ELF32: the first PT_LOAD
    phoff, = struct.unpack_from("<I", img, 28)
    ptype, off, vaddr, _pa, fsz = struct.unpack_from("<IIIII", img, phoff)

    def word(a):
        return struct.unpack_from("<I", img, off + a - vaddr)[0]

    out = []
    for p in json.load(open(progs_path)):
        if p.get("unit") != "VU1" or p.get("dup_of") is not None:
            continue
        a = int(p["addr"], 16)
        code = {}
        for _ in range(p.get("packets", 1)):
            while word(a) == 0:
                a += 4
            c = word(a)
            if (c >> 24) & 0x7F != 0x4A:
                break
            n = ((c >> 16) & 0xFF) or 256
            at = c & 0xFFFF
            for k in range(n):
                code[(at + k) & 2047] = (word(a + 4 + 8 * k), word(a + 8 + 8 * k))
            a += 4 + 8 * n
        if code:
            out.append((p["idx"], code))
    return out


class Gen:
    """vector code: every VF register is a 4-lane local (vec4 r1..r31, acc), NEON on the Vita (mmx_vu1_gen.c HEAD)"""
    def __init__(self, code):
        self.code = code

    @staticmethod
    def R(r):
        return "V0" if r == 0 else "r%d" % r

    def lane(self, r, l):
        return ("0.0f" if l < 3 else "1.0f") if r == 0 else "VLANE(r%d, %d)" % (r, l)

    def operand2(self, u):
        if u.src2 == "i":
            return "VDUPS(vI)"
        if u.src2 == "q":
            return "VDUPS(vQ)"
        if u.bc >= 0:
            return "VDUPS(%s)" % self.lane(u.ft, u.bc) if u.ft == 0 else "VDUPL(%s, %d)" % (self.R(u.ft), u.bc)
        return self.R(u.ft)

    def sel(self, dst, val, mask):
        if mask == 15:
            return "%s = %s;" % (dst, val)
        return "%s = VSEL(M%d, %s, %s);" % (dst, mask, val, dst)

    def upper(self, u):
        """(statements computing u_, commit statements)"""
        b = u.base
        if b in ("NOP", "") or u.name == "NOP":
            return [], []
        if b == "CLIP":
            s = ["{ float w_ = fabsf(%s); uint32_t c_ = (clip << 6) & 0xFFFFFF;" % self.lane(u.ft, 3)]
            for k in range(3):
                x = self.lane(u.fs, k)
                s.append(" if (%s > w_) c_ |= %d; if (%s < -w_) c_ |= %d;" % (x, 1 << (2 * k), x, 2 << (2 * k)))
            s.append(" clip_n = c_; }")
            return s, ["clip = clip_n;"]
        if not u.dest and b not in ("OPMULA", "OPMSUB"):
            return [], []
        rs = self.R(u.fs)
        if b == "ITOF":
            sc = {0: "1.0f", 4: "0.0625f", 12: "(1.0f / 4096)", 15: "(1.0f / 32768)"}[u.shift]
            e = "VITOF(%s)" % rs if u.shift == 0 else "VMUL(VITOF(%s), VDUPS(%s))" % (rs, sc)
            return ["u_ = %s;" % e], ([] if u.ft == 0 else [self.sel(self.R(u.ft), "u_", u.dest)])
        if b == "FTOI":
            sc = {0: "1.0f", 4: "16.0f", 12: "4096.0f", 15: "32768.0f"}[u.shift]
            e = "VFTOI(%s)" % rs if u.shift == 0 else "VFTOI(VMUL(%s, VDUPS(%s)))" % (rs, sc)
            return ["u_ = %s;" % e], ([] if u.ft == 0 else [self.sel(self.R(u.ft), "u_", u.dest)])
        if b == "ABS":
            return ["u_ = VABS(%s);" % rs], ([] if u.ft == 0 else [self.sel(self.R(u.ft), "u_", u.dest)])
        if b in ("OPMULA", "OPMSUB"):
            ft = u.ft
            a = ["%s * %s" % (self.lane(u.fs, 1), self.lane(ft, 2)), "%s * %s" % (self.lane(u.fs, 2), self.lane(ft, 0)),
                 "%s * %s" % (self.lane(u.fs, 0), self.lane(ft, 1))]
            if b == "OPMULA":
                return (["u_ = VMAKE(%s, %s, %s, VLANE(acc, 3));" % tuple(a)], ["acc = u_;"])
            return (["u_ = VMAKE(VLANE(acc, 0) - %s, VLANE(acc, 1) - %s, VLANE(acc, 2) - %s, 0.0f);" % tuple(a)],
                    [] if u.fd == 0 else [self.sel(self.R(u.fd), "u_", 0xE)])
        o2 = self.operand2(u)
        e = {"ADD": "VADD(%s, %s)" % (rs, o2), "SUB": "VSUB(%s, %s)" % (rs, o2), "MUL": "VMUL(%s, %s)" % (rs, o2),
             "MADD": "VMLA(acc, %s, %s)" % (rs, o2), "MSUB": "VMLS(acc, %s, %s)" % (rs, o2),
             "MAX": "VMAX(%s, %s)" % (rs, o2), "MINI": "VMIN(%s, %s)" % (rs, o2)}.get(b)
        if e is None:
            raise SystemExit("vu1gen: upper %s not handled" % u.name)
        if u.acc_dst:
            return ["u_ = %s;" % e], [self.sel("acc", "u_", u.dest)]
        return ["u_ = %s;" % e], ([] if u.fd == 0 else [self.sel(self.R(u.fd), "u_", u.dest)])

    def lower(self, lo, i):
        n = lo.name
        it, is_, id_ = lo.it & 15, lo.is_ & 15, lo.id_ & 15
        ft, fs, d = lo.ft, lo.fs, lo.dest

        def vi(r):
            return "0" if r == 0 else "vi[%d]" % r

        def setvi(r, e):
            return [] if r == 0 else ["vi[%d] = (uint16_t)(%s);" % (r, e)]

        def load(dst, addr):
            if dst == 0 or not d:
                return []
            return ["{ vec4 m_ = VLD(mem[(%s) & 1023]); %s }" % (addr, self.sel(self.R(dst), "m_", d))]

        def store(src, addr):
            if not d:
                return []
            if d == 15:
                return ["VST(mem[(%s) & 1023], %s);" % (addr, self.R(src))]
            return ["{ float *p_ = mem[(%s) & 1023]; VST(p_, VSEL(M%d, %s, VLD(p_))); }" % (addr, d, self.R(src))]

        first = lanes(d)[0] if d else 0
        if n == "NOP":
            return [], None
        if n == "MOVE":
            return ([] if not d or ft == 0 else [self.sel(self.R(ft), self.R(fs), d)]), None
        if n == "MR32":
            return ([] if not d or ft == 0 else [self.sel(self.R(ft), "VROT1(%s)" % self.R(fs), d)]), None
        if n == "LQ":
            return load(ft, "%s + %d" % (vi(is_), lo.imm)), None
        if n == "SQ":
            return store(fs, "%s + %d" % (vi(it), lo.imm)), None
        if n == "LQI":
            return load(ft, vi(is_)) + setvi(is_, "vi[%d] + 1" % is_), None
        if n == "SQI":
            return store(fs, vi(it)) + setvi(it, "vi[%d] + 1" % it), None
        if n == "LQD":
            return setvi(is_, "vi[%d] - 1" % is_) + load(ft, vi(is_)), None
        if n == "SQD":
            return setvi(it, "vi[%d] - 1" % it) + store(fs, vi(it)), None
        if n in ("ILW", "ILWR"):
            a = "%s + %d" % (vi(is_), lo.imm) if n == "ILW" else vi(is_)
            return setvi(it, "memu(%s, %d) & 0xFFFF" % (a, first)), None
        if n in ("ISW", "ISWR"):
            a = "%s + %d" % (vi(is_), lo.imm) if n == "ISW" else vi(is_)
            return ["memu_set(%s, %d, %s);" % (a, l, vi(it)) for l in lanes(d)], None
        if n == "IADD":
            return setvi(id_, "%s + %s" % (vi(is_), vi(it))), None
        if n == "ISUB":
            return setvi(id_, "%s - %s" % (vi(is_), vi(it))), None
        if n == "IADDI":
            return setvi(it, "%s + (%d)" % (vi(is_), lo.imm)), None
        if n == "IADDIU":
            return setvi(it, "%s + %d" % (vi(is_), lo.imm)), None
        if n == "ISUBIU":
            return setvi(it, "%s - %d" % (vi(is_), lo.imm)), None
        if n == "IAND":
            return setvi(id_, "%s & %s" % (vi(is_), vi(it))), None
        if n == "IOR":
            return setvi(id_, "%s | %s" % (vi(is_), vi(it))), None
        if n == "MTIR":
            return setvi(it, "VLANEU(%s, %d) & 0xFFFF" % (self.R(fs), lo.fsf)), None
        if n == "MFIR":
            return ([] if not d or ft == 0 else [self.sel(self.R(ft), "VFROMI((int16_t)%s)" % vi(is_), d)]), None
        if n == "DIV":
            return ["vQ = qdiv(%s, %s);" % (self.lane(fs, lo.fsf), self.lane(ft, lo.ftf))], None
        if n == "SQRT":
            return ["vQ = sqrtf(fabsf(%s));" % self.lane(ft, lo.ftf)], None
        if n == "RSQRT":
            return ["vQ = qdiv(%s, sqrtf(fabsf(%s)));" % (self.lane(fs, lo.fsf), self.lane(ft, lo.ftf))], None
        if n in ("WAITQ", "WAITP", "MFP"):
            return [], None
        if n == "XTOP":
            return setvi(it, "s->top"), None
        if n == "XITOP":
            return setvi(it, "s->itop"), None
        if n == "XGKICK":
            return ["s->kick(%s);" % vi(is_)], None
        if n == "FCAND":
            return ["vi[1] = (clip & 0x%06x) != 0;" % lo.imm], None
        if n == "FCOR":
            return ["vi[1] = ((clip | 0x%06x) & 0xFFFFFF) == 0xFFFFFF;" % lo.imm], None
        if n == "FCEQ":
            return ["vi[1] = (clip & 0xFFFFFF) == 0x%06x;" % lo.imm], None
        if n == "FCSET":
            return ["clip = 0x%06x;" % lo.imm], None
        if n == "FCGET":
            return setvi(it, "clip & 0xFFF"), None
        tgt = "%d" % ((i + 1 + lo.imm) & 2047)
        if n == "B":
            return [], ("goto", "1", tgt, None)
        if n == "BAL":
            return [], ("goto", "1", tgt, setvi(it, "%d" % (i + 2)))
        if n == "JR":
            return [], ("jump", "1", vi(is_), None)
        if n == "JALR":
            return [], ("jump", "1", vi(is_), setvi(it, "%d" % (i + 2)))
        conds = {"IBEQ": "%s == %s" % (vi(it), vi(is_)), "IBNE": "%s != %s" % (vi(it), vi(is_)),
                 "IBLTZ": "(int16_t)%s < 0" % vi(is_), "IBGTZ": "(int16_t)%s > 0" % vi(is_),
                 "IBLEZ": "(int16_t)%s <= 0" % vi(is_), "IBGEZ": "(int16_t)%s >= 0" % vi(is_)}
        if n in conds:
            return [], ("goto", conds[n], tgt, None)
        raise SystemExit("vu1gen: lower %s not handled (instruction %03x)" % (n, i))

    def body(self, i):
        """C of instruction i without its control flow: (lines, branch, ebit)"""
        lo_w, up_w = self.code[i]
        m = decode(lo_w, up_w, i)
        if m.unknown:
            raise SystemExit("vu1gen: unknown instruction at %03x: %s" % (i, m.unknown))
        us, uc = self.upper(m.up)
        if m.ibit:
            ls, br = ["vI = f32(0x%08xu);" % lo_w], None
        else:
            ls, br = self.lower(m.lo, i)
        lines = us + ls + uc
        return lines, br, m.ebit

    def gen(self, name):
        regs = ", ".join("r%d = VLD(s->vf[%d])" % (k, k) for k in range(1, 32))
        save = " ".join("VST(s->vf[%d], r%d);" % (k, k) for k in range(1, 32))
        self.save = "{ %s VST(s->acc, acc); memcpy(s->vi, vi, sizeof vi); s->q = vQ; s->i = vI; s->clip = clip; }" % save
        out = ["int %s(Vu1x *s, uint32_t pc)" % name, "{",
               "    const vec4 V0 = VMAKE(0.0f, 0.0f, 0.0f, 1.0f); (void)V0;",
               "    vec4 %s, acc = VLD(s->acc), u_;" % regs,
               "    uint16_t vi[16]; memcpy(vi, s->vi, sizeof vi);",
               "    float (*mem)[4] = s->mem, vQ = s->q, vI = s->i; uint32_t clip = s->clip, clip_n = 0; (void)clip_n; (void)u_;",
               "    uint32_t jt_; (void)jt_;",
               "    switch (pc) {"]
        for i in sorted(self.code):
            out.append("    case %d: goto L_%d;" % (i, i))
        out += ["    default: return -1;", "    }",
                "dispatch:",
                "    switch (jt_ & 2047) {"]
        for i in sorted(self.code):
            out.append("    case %d: goto L_%d;" % (i, i))
        out += ["    default: %s return (int)(jt_ & 2047);" % self.save, "    }"]
        for i in sorted(self.code):
            lines, br, eb = self.body(i)
            out.append("L_%d:" % i)
            nxt = i + 1
            if br is None and not eb:
                out += ["    " + x for x in lines]
                if nxt not in self.code:
                    out.append("    %s return %d;" % (self.save, nxt))
                continue
            if br is not None:
                kind, cond, target, link = br
                out.append("    {")
                out += ["        " + x for x in lines]
                out.append("        int c_ = %s; uint32_t to_ = %s; (void)to_; (void)c_;" % (cond, target))
                if link:
                    out += ["        " + x for x in link]
                ds, dbr, deb = self.body(nxt) if nxt in self.code else ([], None, False)
                if dbr is not None:
                    raise SystemExit("vu1gen: branch in a delay slot at %03x" % nxt)
                out += ["        " + x for x in ds]                       # the delay slot
                if deb:
                    out.append("        %s return %d;" % (self.save, nxt + 1))
                if kind == "goto":
                    out.append("        if (c_) goto L_%s;" % target if target.isdigit() and int(target) in self.code
                               else "        if (c_) { jt_ = to_; goto dispatch; }")
                    out.append("        goto L_%d;" % (nxt + 1) if (nxt + 1) in self.code else "        %s return %d;" % (self.save, nxt + 1))
                else:
                    out.append("        jt_ = to_; goto dispatch;")
                out.append("    }")
                continue
            # E bit: this instruction and the next one, then the end
            out += ["    " + x for x in lines]
            ds, dbr, deb = self.body(nxt) if nxt in self.code else ([], None, False)
            out += ["    " + x for x in ds]
            out.append("    %s return %d;" % (self.save, nxt + 1))
        out.append("}")
        return out


HEAD = r"""/* mmx_vu1_gen.c - generated by vu1gen.py from the game's VU1 microcode (MEGAMIX-VU1). Do not edit; do not share:
   translated from the game. Each VF register is a 4-lane local: NEON on the Vita, GCC vectors elsewhere. */
#include <math.h>
#include <float.h>
#include <stdint.h>
#include <string.h>
#include "mmx_vu1.h"
#pragma GCC optimize("O2")
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
typedef float32x4_t vec4;
#define VADD(a, b) vaddq_f32(a, b)
#define VSUB(a, b) vsubq_f32(a, b)
#define VMUL(a, b) vmulq_f32(a, b)
#define VMLA(c, a, b) vmlaq_f32(c, a, b)
#define VMLS(c, a, b) vmlsq_f32(c, a, b)
#define VMAX(a, b) vmaxq_f32(a, b)
#define VMIN(a, b) vminq_f32(a, b)
#define VABS(a) vabsq_f32(a)
#define VDUPS(x) vdupq_n_f32(x)
#define VDUPL(v, l) vdupq_n_f32(vgetq_lane_f32(v, l))
#define VLANE(v, l) vgetq_lane_f32(v, l)
#define VLANEU(v, l) vgetq_lane_u32(vreinterpretq_u32_f32(v), l)
#define VSEL(m, a, b) vbslq_f32(m, a, b)
#define VLD(p) vld1q_f32(p)
#define VST(p, v) vst1q_f32(p, v)
#define VFTOI(v) vreinterpretq_f32_s32(vcvtq_s32_f32(v))
#define VITOF(v) vcvtq_f32_s32(vreinterpretq_s32_f32(v))
#define VFROMI(x) vreinterpretq_f32_s32(vdupq_n_s32(x))
#define VROT1(v) vextq_f32(v, v, 1)
static inline vec4 VMAKE(float a, float b, float c, float d) { float t[4] = {a, b, c, d}; return vld1q_f32(t); }
#define MASKV(x, y, z, w) {x ? 0xFFFFFFFFu : 0, y ? 0xFFFFFFFFu : 0, z ? 0xFFFFFFFFu : 0, w ? 0xFFFFFFFFu : 0}
typedef uint32x4_t mvec;
#else
typedef float vec4 __attribute__((vector_size(16)));
typedef int32_t ivec4_ __attribute__((vector_size(16)));
typedef uint32_t mvec __attribute__((vector_size(16)));
#define VADD(a, b) ((a) + (b))
#define VSUB(a, b) ((a) - (b))
#define VMUL(a, b) ((a) * (b))
#define VMLA(c, a, b) ((c) + (a) * (b))
#define VMLS(c, a, b) ((c) - (a) * (b))
static inline vec4 VMAX(vec4 a, vec4 b) { vec4 r; for (int k = 0; k < 4; k++) r[k] = a[k] > b[k] ? a[k] : b[k]; return r; }
static inline vec4 VMIN(vec4 a, vec4 b) { vec4 r; for (int k = 0; k < 4; k++) r[k] = a[k] < b[k] ? a[k] : b[k]; return r; }
static inline vec4 VABS(vec4 a) { vec4 r; for (int k = 0; k < 4; k++) r[k] = fabsf(a[k]); return r; }
#define VDUPS(x) ((vec4){x, x, x, x})
#define VDUPL(v, l) VDUPS((v)[l])
#define VLANE(v, l) ((v)[l])
static inline uint32_t VLANEU(vec4 v, int l) { uint32_t u; float f = v[l]; memcpy(&u, &f, 4); return u; }
static inline vec4 VSEL(mvec m, vec4 a, vec4 b) { mvec ua, ub; memcpy(&ua, &a, 16); memcpy(&ub, &b, 16); ua = (ua & m) | (ub & ~m); memcpy(&a, &ua, 16); return a; }
static inline vec4 VLD(const float *p) { vec4 v; memcpy(&v, p, 16); return v; }
static inline void VST(float *p, vec4 v) { memcpy(p, &v, 16); }
static inline vec4 VFTOI(vec4 v) { ivec4_ r; for (int k = 0; k < 4; k++) { float x = v[k]; r[k] = x >= 2147483520.0f ? 0x7FFFFFFF : x <= -2147483648.0f ? (int32_t)0x80000000 : x != x ? 0 : (int32_t)x; } memcpy(&v, &r, 16); return v; }
static inline vec4 VITOF(vec4 v) { ivec4_ i; memcpy(&i, &v, 16); vec4 r; for (int k = 0; k < 4; k++) r[k] = (float)i[k]; return r; }
static inline vec4 VFROMI(int32_t x) { ivec4_ i = {x, x, x, x}; vec4 v; memcpy(&v, &i, 16); return v; }
#define VROT1(v) ((vec4){(v)[1], (v)[2], (v)[3], (v)[0]})
#define VMAKE(a, b, c, d) ((vec4){a, b, c, d})
#define MASKV(x, y, z, w) {x ? 0xFFFFFFFFu : 0, y ? 0xFFFFFFFFu : 0, z ? 0xFFFFFFFFu : 0, w ? 0xFFFFFFFFu : 0}
#endif
static const mvec M1 = MASKV(0,0,0,1), M2 = MASKV(0,0,1,0), M3 = MASKV(0,0,1,1), M4 = MASKV(0,1,0,0), M5 = MASKV(0,1,0,1),
    M6 = MASKV(0,1,1,0), M7 = MASKV(0,1,1,1), M8 = MASKV(1,0,0,0), M9 = MASKV(1,0,0,1), M10 = MASKV(1,0,1,0),
    M11 = MASKV(1,0,1,1), M12 = MASKV(1,1,0,0), M13 = MASKV(1,1,0,1), M14 = MASKV(1,1,1,0);
static inline float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline float qdiv(float a, float b) { return b != 0.0f ? a / b : (signbit(a) != signbit(b) ? -FLT_MAX : FLT_MAX); }
#define memu(a, l) ({ uint32_t u_; memcpy(&u_, &mem[(a) & 1023][l], 4); u_; })
#define memu_set(a, l, v) do { uint32_t u_ = (uint32_t)(v); memcpy(&mem[(a) & 1023][l], &u_, 4); } while (0)
"""



def main():
    img, progs, outp = sys.argv[1:4]
    out = [HEAD]
    table = []
    for idx, code in read_programs(img, progs):
        g = Gen(code)
        name = "vu1x_prog%d" % idx
        out.append("\n".join(g.gen(name)))
        words = []
        for a in sorted(code):
            words += list(code[a])
        arr = "vu1x_code%d" % idx
        out.append("static const uint32_t %s[] = {%s};" % (arr, ", ".join("0x%08xu" % w for w in words)))
        table.append("    {%d, %d, %s, %s}," % (min(code), len(code), arr, name))
    out.append("const Vu1xProg vu1x_progs[] = {\n%s\n};\nconst int vu1x_nprogs = %d;\n" % ("\n".join(table), len(table)))
    open(outp, "w").write("\n".join(out))
    print("vu1gen: %d programs -> %s" % (len(table), outp))


if __name__ == "__main__":
    main()
