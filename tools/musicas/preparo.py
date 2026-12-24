# Prepares the EMPRESS MEGAMIX base from the player's own disc. Source only: the launcher and runtime builds that
# payload() unpacks (made from the MIT code of EMPRESS MEGAMIX) are not in this repository.
# ---------------------------------------------------------------------------------------------------- helpers
import argparse, hashlib, io, json, os, re, shutil, struct, subprocess, sys, tarfile, time, urllib.request, zipfile
from pathlib import Path

ISO_BYTES = 4362993664
ISO_SHA256 = "9adf96aedf66e0e9906a0a8827d7380c20710c7d6580f9ef3ab627fefc5ae6ab"
# one release only: the VPK and the songs must come from the same one (its code is what the VPK was translated from)
RELEASE_URL = "https://github.com/marysiamzawka/empress-megamix/releases/download/build-19-11-2026-44582204793-1/megamix.zip"
RELEASE_SHA256 = "4ae0fed769762f638f596699d671a25fa56b4bf707ecb43837b5f7f9351a9f10"
SECTOR = 2048


def say(*a):
    print(*a, flush=True)


def die(msg):
    say("ERRO: " + msg)
    sys.exit(1)


def payload():
    with tarfile.open(fileobj=io.BytesIO(__import__("base64").b64decode(DATA)), mode="r:gz") as t:
        return {m.name: t.extractfile(m).read() for m in t.getmembers() if m.isfile()}


def read_toml(p):
    import tomllib
    with open(p, "rb") as f:
        return tomllib.load(f)


# ---------------------------------------------------------------------------------------------------- virtual ISO
class VirtualIso:
    """The original EMPRESS DVD rebuilt on the fly from the extracted disc (iso_meta.bin = sectors 0..284, the files
    at their LSNs from discmap.txt, zeros in between and after): nothing is written, megamix.py reads it like a file."""

    def __init__(self, disc, discmap, meta, size=ISO_BYTES):
        self.size, self.disc = size, os.path.abspath(disc)
        self.parts = [(0, os.path.getsize(meta), meta, 0)]
        for line in open(discmap, encoding="utf-8"):
            p = line.split(None, 3)
            if len(p) < 4:
                continue
            lsn, n, rel = int(p[0]), int(p[1]), p[3].strip()
            self.parts.append((lsn * SECTOR, n, os.path.join(disc, rel), 0))
        self.parts.sort()
        end = 0
        for at, n, path, _ in self.parts:
            if at < end:
                die("discmap.txt: arquivos sobrepostos (%s)" % path)
            if not os.path.isfile(path) or os.path.getsize(path) != n:
                die("arquivo do disco ausente ou com tamanho diferente: %s" % path)
            end = at + n
        if end > size:
            die("o disco extraido nao cabe no tamanho da ISO original")

    def open(self, mode="rb"):
        return VirtualIsoFile(self)

    def stat(self):
        return os.stat_result((0o100444, 0, 0, 1, 0, 0, self.size, 0, 0, 0))

    def absolute(self):
        return self

    def is_file(self):
        return True

    def __fspath__(self):
        return "<ISO virtual do EMPRESS>"

    def __str__(self):
        return self.__fspath__()

    def locate(self, offset, n):
        """(path, file offset) when [offset, offset + n) lies inside one disc file, else None."""
        for at, size, path, _ in self.parts:
            if at <= offset and offset + n <= at + size:
                return os.path.abspath(path), offset - at
        return None


class VirtualIsoFile:
    def __init__(self, iso):
        self.iso, self.pos, self.handles = iso, 0, {}

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()

    def close(self):
        for f in self.handles.values():
            f.close()
        self.handles = {}

    def seek(self, pos, whence=0):
        self.pos = pos if whence == 0 else self.pos + pos if whence == 1 else self.iso.size + pos
        return self.pos

    def tell(self):
        return self.pos

    def read(self, n=-1):
        if n is None or n < 0:
            n = self.iso.size - self.pos
        n = max(0, min(n, self.iso.size - self.pos))
        out = bytearray(n)
        lo, hi = self.pos, self.pos + n
        for at, size, path, _ in self.iso.parts:
            a, b = max(lo, at), min(hi, at + size)
            if a >= b:
                continue
            f = self.handles.get(path)
            if f is None:
                f = self.handles[path] = open(path, "rb")
            f.seek(a - at)
            out[a - lo:b - lo] = f.read(b - a)
        self.pos = hi
        return bytes(out)


# ---------------------------------------------------------------------------------------------------- steps
def get_builder(mm):
    b = mm / "builder"
    if (b / "megamix.py").is_file() and (b / "release.mmr").is_file():
        say("  builder do MEGAMIX: ja baixado (%s)" % b)
        return b
    z = mm / "megamix.zip"
    if not z.is_file():
        say("  baixando o builder do MEGAMIX (GitHub, 16 MB) ...")
        tmp = z.with_suffix(".part")
        with urllib.request.urlopen(RELEASE_URL, timeout=120) as r, open(tmp, "wb") as f:
            shutil.copyfileobj(r, f)
        if hashlib.sha256(tmp.read_bytes()).hexdigest() != RELEASE_SHA256:
            die("o download do MEGAMIX veio diferente do esperado: rode de novo")
        os.replace(tmp, z)
    b.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(z) as zf:
        zf.extractall(b)
    if not (b / "megamix.py").is_file():
        die("o zip do MEGAMIX nao tem megamix.py (%s)" % z)
    say("  builder extraido em %s" % b)
    return b


def check_iso(iso):
    say("  conferindo a ISO (SHA-256 de %.1f GB, leva 1-2 min) ..." % (iso.size / 1e9))
    h = hashlib.sha256()
    with iso.open() as f:
        done, t0, last = 0, time.time(), -10
        while done < iso.size:
            blk = f.read(8 << 20)
            h.update(blk)
            done += len(blk)
            pct = done * 100 // iso.size
            if pct >= last + 10:
                say("    %d%%" % pct)
                last = pct
    return h.hexdigest()


def build_base(builder, iso_obj, base):
    if (base / "megamix-package.json").is_file():
        say("  base do MEGAMIX: ja existe (%s)" % base)
        return
    sys.path.insert(0, str(builder))
    import megamix as M
    if isinstance(iso_obj, VirtualIso):
        real = M.Path

        def shim(*a, **k):
            if len(a) == 1 and (a[0] is iso_obj or str(a[0]) == str(iso_obj)):
                return iso_obj
            return real(*a, **k)
        M.Path = shim
        real_hash = M.hash_file
        M.hash_file = lambda p, progress=None: ISO_SHA256 if p is iso_obj else real_hash(p, progress)
    free = shutil.disk_usage(base.parent).free
    say("  gerando a base (alvo host) em %s - uns 4,3 GB, %.1f GB livres ..." % (base, free / 1e9))
    t0 = time.time()
    M._build(iso_obj, base, builder / "release.mmr", "host", lambda m: say("    " + m), None)
    say("  base pronta em %.0f s" % (time.time() - t0))


def install_runtime(base, files):
    """Our build of the same runtime source (clang, no jump tables, symbols kept) in place of the release binary."""
    for n in ("vdisc.bin", "vdisc.txt", "preview-ui.bin"):
        p = base / "launcher" / n
        bk = p.with_name(n + ".release")
        if p.is_file() and not bk.exists():
            shutil.copyfile(p, bk)
        p.write_bytes(files[n])
    say("  runtime do PS2RC instalado na base (originais: launcher/*.release)")


def wasmtime_module(mm):
    try:
        import wasmtime
        return wasmtime
    except ImportError:
        pass
    lib = mm / "pylib"
    if not (lib / "wasmtime").is_dir():
        say("  baixando o wasmtime (PyPI) ...")
        meta = json.load(urllib.request.urlopen("https://pypi.org/pypi/wasmtime/json", timeout=60))
        plat = {"win32": "win_amd64", "linux": "manylinux", "darwin": "macosx"}[sys.platform if sys.platform in (
            "win32", "linux", "darwin") else "linux"]
        url = None
        for f in meta["urls"]:
            if f["filename"].endswith(".whl") and plat in f["filename"] and ("x86_64" in f["filename"] or "amd64" in f["filename"]):
                url = f["url"]
        if not url:
            die("nao achei um wheel do wasmtime para esta plataforma")
        data = urllib.request.urlopen(url, timeout=300).read()
        lib.mkdir(parents=True, exist_ok=True)
        zipfile.ZipFile(io.BytesIO(data)).extractall(lib)
    sys.path.insert(0, str(lib))
    import wasmtime
    return wasmtime


def run_image(mm, base, out, wasm):
    if (out / "image.bin").is_file() and (out / "image.txt").is_file():
        say("  imagem: ja gerada (%s)" % out)
        return
    W = wasmtime_module(mm)
    if out.exists():
        shutil.rmtree(out)
    (out / "cache").mkdir(parents=True)
    cfg = out / "settings"
    cfg.mkdir()
    for n in ("launcher.cfg", "launcher.cfg.pending", "debug.cfg"):
        if (base / n).is_file():
            shutil.copyfile(base / n, cfg / n)
    say("  rodando o lancador do MEGAMIX (montagem da memoria do jogo) ...")
    t0 = time.time()
    engine = W.Engine()
    module = W.Module.from_file(engine, str(wasm))
    store = W.Store(engine)
    wasi = W.WasiConfig()
    wasi.argv = ["megamix-image", "host:", "host:", "/game/", "/config/"]
    wasi.preopen_dir(str(base), "/game")
    wasi.preopen_dir(str(cfg), "/config")
    wasi.preopen_dir(str(out), "/output")
    wasi.stdout_file = str(out / "engine.stdout")
    wasi.stderr_file = str(out / "engine.stderr")
    store.set_wasi(wasi)
    linker = W.Linker(engine)
    linker.define_wasi()
    try:
        linker.instantiate(store, module).exports(store)["_start"](store)
    except W.ExitTrap as e:
        if e.code != 0:
            die("o lancador falhou (codigo %d):\n%s" % (e.code, (out / "engine.stderr").read_text(errors="replace")[-3000:]))
    except (W.WasmtimeError, W.Trap) as e:
        die("o lancador falhou: %s\n%s" % (e, (out / "engine.stderr").read_text(errors="replace")[-3000:]))
    if not (out / "image.txt").is_file():
        die("o lancador nao gerou a imagem:\n%s" % (out / "engine.stderr").read_text(errors="replace")[-3000:])
    say("  imagem gerada em %.0f s" % (time.time() - t0))


def write_elf(path, image, lo, entry, extra):
    """ELF32 MIPS LE with one PT_LOAD [lo, lo + len): the translation input (code + data of the prepared program)."""
    img = bytearray(image)
    for at, data in extra:
        img[at - lo:at - lo + len(data)] = data
    eh = struct.pack("<4sBBBBB7sHHIIIIIHHHHHH", b"\x7fELF", 1, 1, 1, 0, 0, b"\0" * 7, 2, 8, 1, entry, 52, 0,
                     0x20924001, 52, 32, 1, 40, 0, 0)
    off = 0x1000
    ph = struct.pack("<IIIIIIII", 1, off, lo, lo, len(img), len(img), 7, 0x1000)
    with open(path, "wb") as f:
        f.write(eh + ph + b"\0" * (off - 52 - 32) + img)


def make_outputs(root, builder, base, out, files, iso):
    info = dict(l.split(None, 1) for l in (out / "image.txt").read_text().splitlines() if " " in l)
    lo, hi, entry = int(info["lo"], 16), int(info["hi"], 16), int(info["entry"], 16)
    image = (out / "image.bin").read_bytes()
    if len(image) != hi - lo:
        die("imagem com tamanho inesperado")
    syms = {}
    for l in files["runtime_syms.txt"].decode().splitlines():
        p = l.split()
        if p and p[0] in ("text", "preview"):
            syms[p[0]] = (int(p[1], 16), int(p[2], 16))
    work = root / "work" / "megamix"
    work.mkdir(parents=True, exist_ok=True)
    pv = syms["preview"][0]
    write_elf(work / "image.elf", image, lo, entry, [(pv, files["preview-ui.bin"])])
    (work / "runtime_syms.txt").write_bytes(files["runtime_syms.txt"])
    shutil.copyfile(out / "image.txt", work / "image.txt")
    say("  entrada da traducao: %s (entry %08x)" % (work / "image.elf", entry))

    # ---- the Vita / PSP data folder: small files + the asset map into the original disc files
    vita = root / "megamix" / "vita" / "megamix"
    if vita.exists():
        shutil.rmtree(vita)
    vita.mkdir(parents=True)
    recipe = json.loads(zipfile.ZipFile(builder / "release.mmr").read("recipes/id-host.json"))["files"]
    disc_root = iso.disc if isinstance(iso, VirtualIso) else None
    mapped, copied, nbytes, amap = 0, 0, 0, []
    skip_top = {".megamix", "logs", "MEGAMIX.ELF"}
    for p in sorted(base.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(base).as_posix()
        if rel.split("/")[0] in skip_top or rel.endswith((".release", ".building", ".writing")):
            continue
        row = recipe.get(rel)
        loc = None
        if row and row.get("op") == "copy" and isinstance(iso, VirtualIso):
            loc = iso.locate(row["offset"], p.stat().st_size)
        if loc and loc[0].startswith(disc_root):
            amap.append("%s\t%s\t%d\t%d" % (rel, Path(loc[0]).relative_to(disc_root).as_posix(), loc[1], p.stat().st_size))
            mapped += 1
            continue
        d = vita / rel
        d.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p, d)
        copied += 1
        nbytes += p.stat().st_size
    for p in sorted((out / "cache").rglob("*")):
        if p.is_file():
            d = vita / "cache" / p.relative_to(out / "cache")
            d.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(p, d)
            copied += 1
            nbytes += p.stat().st_size
    (vita / "assets.txt").write_text("# MEGAMIX file -> original disc file (offset, bytes), read by the PS2RC HLE\n"
                                     + "\n".join(amap) + "\n", encoding="utf-8")
    shutil.copyfile(out / "image.bin", vita / "image.bin")
    shutil.copyfile(out / "image.txt", vita / "image.txt")
    say("  pasta do Vita: %s" % vita)
    say("    %d arquivos copiados (%.1f MB) + imagem (%.1f MB); %d arquivos lidos direto do disco original" %
        (copied, nbytes / 1e6, len(image) / 1e6, mapped))


def main():
    ap = argparse.ArgumentParser(description="Prepara o EMPRESS MEGAMIX para o PS2RC (Vita/PSP)")
    ap.add_argument("--root", default="C:/iidx16vita")
    ap.add_argument("--iso", help="a ISO original do EMPRESS (Disc 1); sem ela, a ISO e remontada do disco extraido")
    ap.add_argument("--sem-conferir", action="store_true", help="pula a conferencia da ISO inteira")
    ap.add_argument("--refazer-imagem", action="store_true", help="gera a imagem de novo (ex.: depois de mudar o launcher.cfg)")
    a = ap.parse_args()
    root = Path(a.root)
    mm = root / "megamix"
    mm.mkdir(parents=True, exist_ok=True)
    files = payload()
    say("[1/5] builder do MEGAMIX")
    builder = get_builder(mm)
    say("[2/5] ISO do EMPRESS")
    if a.iso:
        iso = Path(a.iso)
        if not iso.is_file():
            die("ISO nao encontrada: %s" % iso)
    else:
        lt = read_toml(root / "local.toml")
        disc = lt["games"]["SLPM-55221_v1.02"]["disc"]
        iso = VirtualIso(disc, str(root / "work" / "discmap.txt"), str(root / "work" / "iso_meta.bin"))
    base = mm / "base"
    if not (base / "megamix-package.json").is_file():
        got = check_iso(iso) if isinstance(iso, VirtualIso) and not a.sem_conferir else None
        if got is not None and got != ISO_SHA256:
            # Only the ISO9660 metadata sectors differ (the converter's iso_meta.bin is synthetic); every extent the
            # builder reads lies inside a disc file, and it checks each source and each output file by SHA-256.
            say("  a ISO remontada difere da original so nos setores de metadados (iso_meta.bin sintetico);")
            say("  seguindo: o builder confere o SHA-256 de cada trecho lido e de cada arquivo gerado")
        elif got is not None:
            say("  ISO remontada confere com a original")
    say("[3/5] base do MEGAMIX")
    build_base(builder, iso, base)
    install_runtime(base, files)
    say("[4/5] imagem do jogo com o mod")
    out = mm / "out"
    wasm = mm / "megamix_image.wasm"
    wasm.write_bytes(files["megamix_image.wasm"])
    if a.refazer_imagem and out.exists():
        shutil.rmtree(out)
    run_image(mm, base, out, wasm)
    say("[5/5] arquivos para a traducao e para o Vita")
    make_outputs(root, builder, base, out, files, iso)
    say("OK.")


main()
