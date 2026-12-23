"""trapset.py - the trap set of the SLPM-55221 pack: the translated functions whose memory accesses must reach
the PS2RC hardware model (hle/core/hle_mmio.c) instead of being masked into guest RAM. Same rules as the reference
pack's convert/trapset.py:
  1. static: a register loaded with a hardware upper half (lui 0x1000/0x1001, 0x1100/0x1101, 0x1200/0x1201 or the
     KSEG1 views 0xB000..) - or derived from it by addiu/ori/daddiu/addu/or/daddu - is the base of a load / store;
  2. Sony libraries that drive hardware through pointers in data (DMA, graphics, IPU, VIF/VU) - by name from the
     pack's analysis/sce_matches.json;
  3. optional: function lists of runs (--profile FILE, first word of a line = fn_XXXXXXXX).
The function set is discovered exactly as translate.py does it ([memory] code + ctor_code from the entry point).

    python3 tools/trapset.py --repo PS2RC [--pack SLPM-55221_v1.02] --out FILE [--profile FILE ...]
instalar.py runs it.
"""
import argparse
import json
import os
import sys

ap = argparse.ArgumentParser()
ap.add_argument("--repo", required=True)
ap.add_argument("--pack", default="SLPM-55221_v1.02")
ap.add_argument("--out", required=True)
ap.add_argument("--profile", action="append", default=[])
a = ap.parse_args()
sys.path.insert(0, a.repo)
from ps2rc import pack as _pack                                  # noqa: E402
from ps2rc.image import load_elf                                # noqa: E402
from ps2rc.analysis.functions import discover_functions         # noqa: E402

HW_LUI = set()
for base in (0x1000, 0x1100, 0x1200, 0xB000, 0xB100, 0xB200):
    HW_LUI |= {base, base + 1}
SCE_PREFIXES = ("sceDma", "sceGs", "sceIpu", "WaitDma", "WatchDma", "defStopDMA", "_waitIpuIdle", "_sceMpegWaitIpu",
                "_sceMpegStopIpuDma", "sceVif", "sceVu0", "sceVu1", "sceGif")
MEM_OPS = {0x1A, 0x1B, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D,
           0x2E, 0x31, 0x36, 0x37, 0x39, 0x3E, 0x3F}
ADD_IMM = {0x09, 0x0D, 0x19}
ADD_REG = {0x21, 0x25, 0x2D}

p = _pack.load(a.pack)
img = load_elf(os.path.join(p.disc(), p.get("id.boot_elf"))).stripped()
code = [tuple(p.get("memory.code"))] + ([tuple(p.get("memory.ctor_code"))] if p.get("memory.ctor_code") else [])
fns = discover_functions(img, code, extra_seeds=[img.entry]).functions
why = {}
for addr, fn in fns.items():
    hw, lui_seen = set(), set()
    for pc in sorted(fn.addrs):
        try:
            w = img.word(pc)
        except Exception:
            continue
        op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if op == 0x0F and (w & 0xFFFF) in HW_LUI and rt:
            hw.add(rt)
            lui_seen.add(w & 0xFFFF)
        elif op in ADD_IMM and rs in hw and rt:
            hw.add(rt)
        elif op == 0 and (w & 63) in ADD_REG and (rs in hw or rt in hw) and rd:
            hw.add(rd)
        elif op in MEM_OPS and rs in hw:
            why.setdefault("fn_%08x" % addr, set()).add("hw base (lui %s)" % "/".join("%04x" % u for u in sorted(lui_seen)))
n_static = len(why)
mpath = os.path.join(p.dir if hasattr(p, "dir") else os.path.join(a.repo, "games", a.pack), "analysis", "sce_matches.json")
if not os.path.exists(mpath):
    mpath = os.path.join(a.repo, "games", a.pack, "analysis", "sce_matches.json")
n_sce = 0
if os.path.exists(mpath):
    for x in json.load(open(mpath, encoding="utf-8")):
        if x.get("where", "main") == "main" and x["name"].startswith(SCE_PREFIXES):
            name = "fn_%s" % x["addr"].lower()
            if int(x["addr"], 16) in fns:
                if name not in why:
                    n_sce += 1
                why.setdefault(name, set()).add("sce " + x["name"])
else:
    print("note: no %s - Sony library names not used" % mpath)
n_dyn = 0
for prof in a.profile:
    for ln in open(prof, encoding="utf-8", errors="replace"):
        parts = ln.split()
        if parts and parts[0].startswith("fn_"):
            name = parts[0].replace("__guest", "").replace("__stub", "")
            if name not in why:
                n_dyn += 1
            why.setdefault(name, set()).add("seen " + os.path.basename(prof))
os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
with open(a.out, "w", encoding="ascii", newline="\n") as f:
    f.write("# trap set (trapset.py): %d functions - static lui %d, Sony hardware libraries +%d, profiles +%d\n"
            % (len(why), n_static, n_sce, n_dyn))
    for n in sorted(why):
        f.write("%s  # %s\n" % (n, ", ".join(sorted(why[n]))))
print("functions discovered: %d" % len(fns))
print("trap set: %d functions (static %d, sce +%d, profiles +%d) -> %s" % (len(why), n_static, n_sce, n_dyn, a.out))
for n in ("fn_00139c50", "fn_001021c0"):
    print("  %s %s" % (n, "IN the set (%s)" % ", ".join(sorted(why[n])) if n in why else "not in the set"))
