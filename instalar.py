#!/usr/bin/env python3
"""instalar.py - faz tudo, do seu disco ate o VPK do PS Vita.

    python3 instalar.py --iso "C:/caminho/EMPRESS.iso"

O que ele faz (cada etapa pronta e pulada na proxima vez; se algo parar, rode o mesmo comando de novo):
  1. confere as ferramentas e o espaco em disco
  2. baixa o PS2RC v0.2.1 e aplica as mudancas deste repositorio
  3. confere a ISO do seu disco (SLPM-55221, versao 1.02); ela nao e extraida, so lida
  4. gera o que vem do disco: driver de som e lista de funcoes
  5. baixa o EMPRESS MEGAMIX e prepara o jogo com ele
  6. traduz o jogo para C
  7. compila e gera o VPK, com todos os arquivos do jogo preparado dentro
  8. com --vita, copia o VPK e a ISO para o Vita

Opcoes:
  --pasta PASTA    onde trabalhar (padrao: C:/iidx16vita no Windows, ~/iidx16vita nos outros); uns 6 GB livres
  --vita G:        copia o VPK e a ISO para o Vita ligado no USB (so o que falta)
  --jobs N         compilacoes ao mesmo tempo (padrao: metade dos nucleos)
  --conferir       so a etapa 1
  --ate N          para depois da etapa N
  --sem-conferir-iso   nao calcula o SHA-256 da ISO (leva 1-2 minutos)
  --guardar-base   nao apaga a base do MEGAMIX (4,3 GB) depois de usada

Nada do que ele gera pode ser publicado: sao arquivos e codigo do seu disco.
No Windows, rode no terminal MSYS2 CLANG64. So usa a biblioteca padrao do Python (3.11 ou mais novo).
"""
import argparse, filecmp, hashlib, io, json, os, re, shutil, struct, subprocess, sys, tarfile, time, urllib.request, zlib
from pathlib import Path

REPO = Path(__file__).resolve().parent
BASE, MMX = "SLPM-55221_v1.02", "SLPM-55221_MEGAMIX"
PS2RC_URL, PS2RC_TAG = "https://github.com/SandstoneDev/PS2RC.git", "v0.2.1"
PS2RC_COMMIT = "8cd56bb6feee32f963d6e430ff0eda85565d1005"
PATCH = REPO / "patches" / "ps2rc-v0.2.1-vita.patch"
ISO_BYTES = 4362993664
ISO_SHA256 = "9adf96aedf66e0e9906a0a8827d7380c20710c7d6580f9ef3ab627fefc5ae6ab"
ELF_SHA256 = "0daef4193e51ed3c49f49db9d84aa673d9aab783d004bec4fa6a02f6d520914f"
VGL = {"include": ["vitaGL.h", "vitashark.h", "shacccg_ext.h", "math_neon.h"],
       "lib": ["libvitaGL.a", "libvitashark.a", "libSceShaccCgExt.a", "libmathneon.a"]}
VGL_NEW = "vglForceAllocAligned"                              # in vitaGL.h since october 2026: older versions do not serve
# vitaGL and what it needs: the vitasdk's own packages, always the versions this port was tested with
VGL_URL = "https://github.com/vitasdk/vitasdk-autobuild/releases/download/packages-2026.08-snapshot-20261215.92.1/"
VGL_PKGS = {"vitaGL-0.0.0.r1574.ga226645-1-vita.pkg.tar.xz": "da89b906a938117a3c8e0dd581d9e9e8175ce82c7a81690e37590ddd140b0414",
            "vitaShaRK-1.7-1-vita.pkg.tar.xz": "d41879db12c8e1434dc41d9936b14701a9d064b24b8b1c56a74680099db632a9",
            "SceShaccCgExt-1.0.1-2-vita.pkg.tar.xz": "535bd8d6845d2ec6e9924efba98c1b8cb7432fffdc84ce07dc164442d5cdd148",
            "libmathneon-0.0.0.r11.g0faab81-1-vita.pkg.tar.xz": "a95d46d74f6e7acab5986592aec2432f8395af0975551d29dfe9a04421e25184"}
WIN = os.name == "nt" or sys.platform in ("cygwin", "msys")
TOTAL = 8


def say(*a):
    print(*a, flush=True)


def die(msg):
    say("\n=== ERRO: " + msg)
    say("    Corrija e rode o mesmo comando de novo: ele continua de onde parou.")
    sys.exit(1)


def step(n, title):
    say("\n[%d/%d] %s" % (n, TOTAL, title))


def posix(p):
    """A path the MSYS2 shell and Python both take: C:/x."""
    return str(p).replace("\\", "/")


def run(cmd, cwd=None, env=None, log=None, what=None):
    """Runs a command; on an error shows the end of its output and stops."""
    cmd = [str(c) for c in cmd]
    cmd[0] = shutil.which(cmd[0], path=(env or os.environ).get("PATH")) or cmd[0]   # Windows would try its own bash.exe (WSL) first
    r = subprocess.run(cmd, cwd=cwd and str(cwd), env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, errors="replace")
    if log:
        Path(log).parent.mkdir(parents=True, exist_ok=True)
        Path(log).write_text(r.stdout, encoding="utf-8")
    if r.returncode:
        say("\n".join(r.stdout.splitlines()[-25:]))
        die("%s falhou%s" % (what or os.path.basename(cmd[0]), " (saida completa: %s)" % posix(log) if log else ""))
    return r.stdout


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while blk := f.read(8 << 20):
            h.update(blk)
    return h.hexdigest()


def tree_hash(*tops):
    h = hashlib.sha256()
    for top in tops:
        for p in sorted(Path(top).rglob("*")) if Path(top).is_dir() else [Path(top)]:
            if p.is_file() and "__pycache__" not in p.parts:
                h.update(p.name.encode() + b"\0" + p.read_bytes())
    return h.hexdigest()


class Done:
    """What is ready, and made from what: pasta/estado.json."""
    def __init__(self, root):
        self.path = root / "estado.json"
        self.d = json.loads(self.path.read_text()) if self.path.is_file() else {}

    def is_(self, key, value, *files):
        return self.d.get(key) == value and all(Path(f).exists() for f in files)

    def set(self, key, value):
        self.d[key] = value
        tmp = self.path.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.d, indent=1))
        os.replace(tmp, self.path)


# ------------------------------------------------------------------------------------------------ 1. tools
def vitasdk():
    for c in (os.environ.get("VITASDK"), "C:/msys64/usr/local/vitasdk" if WIN else None, "/usr/local/vitasdk", str(Path.home() / "vitasdk")):
        if c and (Path(c) / "bin").is_dir():
            return Path(c)
    return None


def check_tools(root):
    bad = []
    if sys.version_info < (3, 11):
        bad.append("Python %d.%d: precisa do 3.11 ou mais novo" % sys.version_info[:2])
    pac = "pacman -S git make mingw-w64-clang-x86_64-python" if WIN else "instale pelo gerenciador de pacotes"
    for t in ("git", "make", "bash"):
        if not shutil.which(t):
            bad.append("falta o %s (%s)" % (t, pac))
    sdk = vitasdk()
    if not sdk:
        bad.append("falta o VitaSDK (https://vitasdk.org); depois de instalar, defina a variavel VITASDK")
    else:
        for t in ("arm-vita-eabi-gcc", "vita-elf-create", "vita-make-fself", "vita-mksfoex", "vita-pack-vpk"):
            if not shutil.which(t, path=str(sdk / "bin")):
                bad.append("VitaSDK sem o %s: instalacao incompleta (%s)" % (t, posix(sdk)))
        if not (sdk / "arm-vita-eabi" / "lib" / "libtaihen_stub.a").is_file():
            bad.append("falta a biblioteca taihen no VitaSDK: vdpm taihen")
    free = shutil.disk_usage(root).free / 1e9
    need = 1 if (root / "megamix" / "vita" / "megamix" / "assets.txt").is_file() or (root / "megamix" / "base" / "megamix-package.json").is_file() else 6
    if free < need:
        bad.append("so %.1f GB livres em %s: precisa de uns %d GB" % (free, posix(root), need))
    for b in bad:
        say("  - " + b)
    if bad:
        die("%d coisa(s) para resolver antes de comecar" % len(bad))
    say("  ferramentas certas; VitaSDK em %s; %.0f GB livres" % (posix(sdk), free))
    return sdk


def vgl_ok(top):
    h = top / "include" / "vitaGL.h"
    return all((top / sub / f).is_file() for sub, fs in VGL.items() for f in fs) and VGL_NEW in h.read_text(errors="replace")


def graphics_libs(root, sdk):
    """The folder (include/ + lib/) of vitaGL and the libraries it needs, for this project alone: the VitaSDK stays as it is.
    Only when they cannot be downloaded, the VitaSDK's own - if they are new enough."""
    own, top = root / "vitagl", sdk / "arm-vita-eabi"
    if vgl_ok(own):
        return own
    say("  baixando a vitaGL (so para este projeto: o VitaSDK nao muda) ...")
    part = root / "vitagl.baixando"
    shutil.rmtree(part, ignore_errors=True)
    try:
        for name, want in VGL_PKGS.items():
            data = urllib.request.urlopen(VGL_URL + name, timeout=120).read()
            if hashlib.sha256(data).hexdigest() != want:
                raise OSError("%s difere do esperado" % name)
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:xz") as t:
                for m in t:
                    q = m.name.split("/")
                    if m.isfile() and len(q) > 1 and q[-1] in VGL.get(q[-2], ()):
                        d = part / q[-2] / q[-1]
                        d.parent.mkdir(parents=True, exist_ok=True)
                        d.write_bytes(t.extractfile(m).read())
        if not vgl_ok(part):
            raise OSError("pacotes incompletos")
    except (OSError, tarfile.TarError) as e:
        if vgl_ok(top):
            say("  nao consegui baixar (%s): uso a vitaGL do VitaSDK" % e)
            return top
        die("nao consegui baixar a vitaGL (%s), e a do VitaSDK falta ou e antiga" % e)
    shutil.rmtree(own, ignore_errors=True)
    os.replace(part, own)
    return own


# ------------------------------------------------------------------------------------------------ 2. PS2RC + packs
def get_ps2rc(root, done, sdk):
    ps2 = root / "PS2RC"
    want = sha(PATCH)
    if not done.is_("ps2rc", want, ps2 / "mk" / "build.sh"):
        git = ["git", "-c", "core.autocrlf=false", "-c", "core.longpaths=true"]
        if not (ps2 / ".git").exists():
            if ps2.exists():
                die("%s existe e nao foi feita por este instalador: escolha outra --pasta" % posix(ps2))
            say("  baixando o PS2RC %s ..." % PS2RC_TAG)
            part = root / "PS2RC.baixando"
            shutil.rmtree(part, ignore_errors=True)
            run(git + ["clone", "-q", "--depth", "1", "--branch", PS2RC_TAG, PS2RC_URL, posix(part)], what="o download do PS2RC")
            got = run(git + ["-C", posix(part), "rev-parse", "HEAD"]).strip()
            if got != PS2RC_COMMIT:
                die("o PS2RC %s baixado e o commit %s, e nao %s" % (PS2RC_TAG, got, PS2RC_COMMIT))
            os.replace(part, ps2)
        for g in (BASE, MMX):                                  # links or copies of the packs: made again below
            drop(ps2 / "games" / g)
        run(git + ["-C", posix(ps2), "reset", "-q", "--hard", PS2RC_COMMIT])
        run(git + ["-C", posix(ps2), "clean", "-q", "-fd"])
        run(git + ["-C", posix(ps2), "apply", "--whitespace=nowarn", posix(PATCH)], what="aplicar as mudancas no PS2RC")
        done.set("ps2rc", want)
        say("  PS2RC pronto, com as mudancas para o Vita")
    else:
        say("  PS2RC: ja pronto")
    # the packs: this repository's files over the copy in the work folder (generated files there stay)
    for g in (BASE, MMX):
        src, dst = REPO / "packs" / g, root / "packs" / g
        have = {p.relative_to(src) for p in src.rglob("*") if p.is_file() and "__pycache__" not in p.parts}
        for rel in have:
            a, b = src / rel, dst / rel
            data = a.read_bytes()
            if not b.is_file() or b.read_bytes() != data:
                b.parent.mkdir(parents=True, exist_ok=True)
                b.write_bytes(data)
        for p in list(dst.rglob("*.[ch]")):                    # a source that left the repository
            if p.relative_to(dst) not in have and p.name not in ("sddrv_gen.h", "mmx_vu1_gen.c", "mmx_version.h"):
                p.unlink()
        link(ps2 / "games" / g, dst)
    v = 'Git %s' % git_version()
    vh = root / "packs" / MMX / "src" / "mmx_version.h"
    text = '#define MMX_VERSION "%s"\n' % v
    if not vh.is_file() or vh.read_text() != text:
        vh.write_text(text)
    libs = graphics_libs(root, sdk)
    for sub, fs in VGL.items():
        for f in fs:
            d = ps2 / "lib" / "vitagl" / sub / f
            s = libs / sub / f
            if not d.is_file() or not filecmp.cmp(s, d, shallow=False):
                shutil.rmtree(root / "build" / "obj" / "hle", ignore_errors=True)      # compiled with the other version
                d.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(s, d)
    disc = posix(root / "discs" / "SLPM-55221")
    toml = ('# feito por instalar.py\n[paths]\nwork = "%s"\nanalysis = "%s"\n\n[games."%s"]\ndisc = "%s"\n\n[games."%s"]\ndisc = "%s"\n'
            % (posix(root / "work"), posix(root / "work" / "analysis"), BASE, disc, MMX, disc))
    for p in (root / "local.toml", ps2 / "local.toml"):
        if not p.is_file() or p.read_text(encoding="utf-8") != toml:
            p.write_text(toml, encoding="utf-8")
    return ps2


def git_version():
    r = subprocess.run(["git", "-C", str(REPO), "log", "-1", "--format=%h %cs"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    return re.sub(r"[^\w .-]", "", r.stdout.strip()) or "sem git"


def drop(p):
    """Removes a link (never what it points to) or a folder."""
    if os.path.islink(p):
        os.unlink(p)
    elif WIN and os.path.lexists(p) and getattr(os.path, "isjunction", lambda x: os.path.realpath(x) != os.path.abspath(x))(p):
        os.rmdir(p)
    elif p.is_dir():
        shutil.rmtree(p)


def link(at, to):
    if at.exists() and os.path.realpath(at) == os.path.realpath(to):
        return
    drop(at)
    if WIN:                                                    # a junction needs no administrator rights
        import _winapi
        _winapi.CreateJunction(str(to), str(at))
    else:
        os.symlink(to, at, target_is_directory=True)


# ------------------------------------------------------------------------------------------------ 3. the disc
SMALL = 8 << 20                                                # smaller files of the disc are extracted, the others stay in the ISO


def get_disc(root, ps2, done, iso, check):
    work, out = root / "work", root / "discs" / "SLPM-55221"
    dm, meta = work / "discmap.txt", work / "iso_meta.bin"
    if iso:
        iso = Path(iso).resolve()
        if not iso.is_file():
            die("ISO nao encontrada: %s" % iso)
    if done.is_("disco", ISO_SHA256, dm, meta, out / "SLPM_552.21"):
        if iso and str(iso) != done.d.get("iso"):              # moved: the same size and program are enough here
            if iso.stat().st_size != ISO_BYTES or program_of(ps2, iso) != ELF_SHA256:
                die("%s nao e a ISO conferida antes" % iso)
            done.set("iso", str(iso))
        say("  disco: ja conferido")
        return out
    if not iso:
        die("diga onde esta a ISO do seu disco:  --iso \"C:/caminho/EMPRESS.iso\"")
    if program_of(ps2, iso) != ELF_SHA256:
        die("esta ISO nao e o disco 1 do beatmania IIDX 16 EMPRESS + PREMIUM BEST, versao 1.02 (SLPM-55221)")
    if check:
        say("  conferindo a ISO inteira (1-2 minutos) ...")
        if sha(iso) != ISO_SHA256:
            die("a ISO tem o programa certo, mas o resto difere da copia conhecida. Gere a ISO de novo a partir do disco.\n"
                "    (se tiver certeza de que ela esta boa: --sem-conferir-iso)")
    from ps2rc.convert import disc as D
    d = D.IsoDisc(str(iso))
    try:
        for f in d.files:
            p = out.joinpath(*f.rel.split("/"))
            if f.size > SMALL or (p.is_file() and p.stat().st_size == f.size):
                continue
            p.parent.mkdir(parents=True, exist_ok=True)
            tmp = p.with_name(p.name + ".parte")
            with open(tmp, "wb") as o:
                for blk in d.iter_chunks(f):
                    o.write(blk)
            os.replace(tmp, p)
        work.mkdir(parents=True, exist_ok=True)
        dm.write_bytes(d.discmap_text().encode("ascii"))
        meta.write_bytes(D.iso_meta(d, "real"))
    finally:
        d.close()
    done.set("iso", str(iso))
    done.set("disco", ISO_SHA256)
    say("  ISO conferida: %s (nao a apague: ela e lida daqui)" % posix(iso))
    return out


def program_of(ps2, iso):
    """SHA-256 of the game's program in the ISO, None = it is not there."""
    if str(ps2) not in sys.path:
        sys.path.insert(0, str(ps2))
    from ps2rc.convert import disc as D
    try:
        d = D.IsoDisc(str(iso))
    except D.DiscError:
        return None
    try:
        f = d.find("SLPM_552.21")
        return hashlib.sha256(d.read(f)).hexdigest() if f else None
    finally:
        d.close()


def disc_map(root):
    """(sector, size, path) of every file of the disc."""
    for line in (root / "work" / "discmap.txt").read_text(encoding="ascii").splitlines():
        p = line.split(None, 3)
        if len(p) == 4:
            yield int(p[0]), int(p[1]), p[3].strip()


def in_folder(root, folder):
    """Are all the disc's files in this folder (an installation of before, or a card without the ISO)?"""
    return all((folder / rel).is_file() and (folder / rel).stat().st_size == n for _, n, rel in disc_map(root))


def the_iso(done):
    iso = Path(done.d.get("iso") or "?")
    if not iso.is_file() or iso.stat().st_size != ISO_BYTES:
        die("a ISO do disco nao esta mais em %s: diga onde ela esta com  --iso" % (posix(iso) if done.d.get("iso") else "nenhum lugar conhecido"))
    return iso


# ------------------------------------------------------------------------------------------------ 4. made from the disc
def py_env(root, ps2):
    e = dict(os.environ)
    lib = root / "megamix" / "pylib"
    e["PYTHONPATH"] = os.pathsep.join([str(ps2)] + ([str(lib)] if lib.is_dir() else []) + ([e["PYTHONPATH"]] if e.get("PYTHONPATH") else []))
    e["PS2RC_LOCAL"] = posix(root / "local.toml")
    e["PYTHONUTF8"] = "1"
    return e


def from_disc(root, ps2, done, disc):
    key = tree_hash(ps2 / "ps2rc" / "iop", ps2 / "ps2rc" / "analysis", REPO / "tools" / "trapset.py", REPO / "packs" / BASE / "pack.toml",
                    REPO / "packs" / BASE / "analysis")
    gen, trap = root / "packs" / BASE / "src" / "sddrv_gen.h", root / "work" / "trapset.txt"
    if done.is_("do_disco", key, gen, trap):
        say("  driver de som e lista de funcoes: ja prontos")
        return
    say("  traduzindo o driver de som ...")
    env = py_env(root, ps2)
    run([sys.executable, "-m", "ps2rc.iop", "gen", posix(disc / "MODULES" / "SDDRVIOP.IRX"), "-o", posix(gen), "--sym", "sddrv_irx"],
        cwd=ps2, env=env, log=root / "logs" / "som.log", what="a traducao do driver de som")
    g = gen.read_text(errors="replace")
    if any(("case 0x0000%su" % h) not in g for h in ("16e0", "1fc8", "23c4", "4d98")):
        gen.unlink()
        die("a traducao do driver de som saiu incompleta")
    say("  procurando as funcoes que falam com o hardware ...")
    run([sys.executable, posix(REPO / "tools" / "trapset.py"), "--repo", posix(ps2), "--pack", BASE, "--out", posix(trap)],
        cwd=ps2, env=env, log=root / "logs" / "funcoes.log", what="a lista de funcoes")
    done.set("do_disco", key)


# ------------------------------------------------------------------------------------------------ 5. MEGAMIX
def load_prep():
    """tools/musicas/preparo.py without its last line (main())."""
    import types
    p = REPO / "tools" / "musicas" / "preparo.py"
    src = p.read_text(encoding="utf-8").rstrip()
    if not src.endswith("\nmain()"):
        die("tools/musicas/preparo.py diferente do esperado")
    m = types.ModuleType("preparo")
    m.__file__ = str(p)
    exec(compile(src[:-len("main()")], str(p), "exec"), m.__dict__)
    m.die = die
    return m


def runtime_files():
    d, out = REPO / "tools" / "megamix" / "runtime", {}
    for line in (REPO / "tools" / "megamix" / "runtime.sha256").read_text().splitlines():
        want, name = line.split()
        data = (d / name).read_bytes() if (d / name).is_file() else b""
        if hashlib.sha256(data).hexdigest() != want:
            die("tools/megamix/runtime/%s ausente ou alterado: baixe o repositorio de novo" % name)
        out[name] = data
    return out


def real_iso(P, path, disc, root):
    """The ISO file with what preparo.py asks of its VirtualIso: which file of the disc a place belongs to."""
    class RealIso(P.VirtualIso):
        def __init__(self):
            self.size, self.disc = path.stat().st_size, os.path.abspath(disc)
            self.parts = sorted((lsn * 2048, n, os.path.join(self.disc, rel), 0) for lsn, n, rel in disc_map(root))

        def open(self, mode="rb"):
            return open(path, "rb")

        def __fspath__(self):
            return "<%s>" % path.name
    return RealIso()


def megamix(root, done, disc, keep):
    files = runtime_files()
    key = hashlib.sha256(json.dumps({n: hashlib.sha256(d).hexdigest() for n, d in files.items()}, sort_keys=True).encode()).hexdigest()
    elf = root / "work" / "megamix" / "image.elf"             # the translation input; the Vita loads mv / image.elf
    mv = root / "megamix" / "vita" / "megamix"
    if done.is_("megamix", key, elf, mv / "assets.txt", mv / "image.elf"):
        say("  MEGAMIX: ja preparado")
        return elf
    P = load_prep()
    mm = root / "megamix"
    mm.mkdir(parents=True, exist_ok=True)
    builder = P.get_builder(mm)
    if in_folder(root, disc):                                  # extracted by an older version of this script
        iso = P.VirtualIso(str(disc), str(root / "work" / "discmap.txt"), str(root / "work" / "iso_meta.bin"))
    else:
        iso = real_iso(P, the_iso(done), disc, root)
    base, out = mm / "base", mm / "out"
    try:
        P.build_base(builder, iso, base)
    except (ValueError, OSError) as e:
        die("o construtor do MEGAMIX parou: %s\n    Se fala em SHA256, a ISO nao e igual a copia conhecida do disco." % e)
    P.install_runtime(base, files)
    wasm = mm / "megamix_image.wasm"
    if not wasm.is_file() or wasm.read_bytes() != files["megamix_image.wasm"]:
        wasm.write_bytes(files["megamix_image.wasm"])
        shutil.rmtree(out, ignore_errors=True)
    P.run_image(mm, base, out, wasm)
    P.make_outputs(root, builder, base, out, files, iso)
    info = dict(l.split(None, 1) for l in (out / "image.txt").read_text().splitlines() if " " in l)
    P.write_elf(mv / "image.elf", (out / "image.bin").read_bytes(), int(info["lo"], 16), int(info["entry"], 16), [])
    for n in ("image.bin", "image.txt"):
        (mv / n).unlink(missing_ok=True)
    done.set("megamix", key)
    if not keep:
        say("  apagando a base (4,3 GB): o que ela tinha ja foi usado")
        shutil.rmtree(base, ignore_errors=True)
    return elf


# ------------------------------------------------------------------------------------------------ 6. translation
def translate(root, ps2, done, elf):
    env = py_env(root, ps2)
    key = tree_hash(elf, ps2 / "ps2rc", root / "packs" / MMX / "hooks.def", root / "packs" / MMX / "runtime_syms.txt",
                    root / "packs" / MMX / "pack.toml", root / "work" / "trapset.txt")
    if done.is_("traducao", key, root / "work" / "trans_megamix" / "stats.json"):
        say("  traducao: ja pronta")
    else:
        say("  traduzindo o jogo (alguns minutos) ...")
        run([sys.executable, "ps2rc/pipeline/translate.py", "--pack", MMX], cwd=ps2, env=env, log=root / "logs" / "traducao.log", what="a traducao")
        done.set("traducao", key)
    g = root / "packs" / MMX
    vu = g / "src" / "mmx_vu1_gen.c"
    key = tree_hash(elf, g / "vu1gen.py", root / "packs" / BASE / "analysis" / "vu_programs.json")
    if done.is_("vu1", key, vu):
        return
    say("  gerando os programas dos fundos dos menus ...")
    run([sys.executable, posix(g / "vu1gen.py"), posix(elf), posix(root / "packs" / BASE / "analysis" / "vu_programs.json"), posix(vu)],
        cwd=ps2, env=env, log=root / "logs" / "vu1.log", what="a geracao dos programas dos menus")
    done.set("vu1", key)


# ------------------------------------------------------------------------------------------------ 7. the VPK
def png8(path, w, h, pixel, palette):
    """An 8-bit palette PNG (the only kind the Vita's LiveArea takes)."""
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    rows = b"".join(b"\0" + bytes(pixel(x, y) for x in range(w)) for y in range(h))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 3, 0, 0, 0))
                     + chunk(b"PLTE", b"".join(bytes(c) for c in palette)) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def live_area(root):
    """The player's own pictures (sce_sys/ in the work folder), else plain ones: seven keys and a turntable."""
    own = root / "sce_sys"
    if (own / "icon0.png").is_file():
        return own
    d = root / "work" / "sce_sys"
    if not (d / "livearea" / "contents" / "template.xml").is_file():
        pal = [(12, 14, 30), (235, 238, 245), (40, 90, 220), (225, 60, 90), (30, 36, 70)]

        def deck(w, h, u, ox, oy):
            def px(x, y):
                X, Y = (x - ox) / u, (y - oy) / u
                r = (X - 2) ** 2 + (Y - 2.5) ** 2
                if r < 4:
                    return 3 if r < 0.5 else 1 if r > 3.2 else 4
                for k in range(7):
                    a, b = 4.6 + k * 0.62, 2.7 if k % 2 == 0 else 0.6
                    if a <= X < a + 0.9 and b <= Y < b + 1.7:
                        return 1 if k % 2 == 0 else 2
                return 0
            return px
        png8(d / "icon0.png", 128, 128, deck(128, 128, 12, 8, 34), pal)
        c = d / "livearea" / "contents"
        png8(c / "bg.png", 840, 500, deck(840, 500, 60, 150, 90), pal)
        png8(c / "startup.png", 280, 158, deck(280, 158, 24, 30, 20), pal)
        (c / "template.xml").write_text('<?xml version="1.0" encoding="utf-8"?>\n<livearea style="a1" format-ver="01.00" content-rev="1">\n'
                                        "  <livearea-background><image>bg.png</image></livearea-background>\n"
                                        "  <gate><startup-image>startup.png</startup-image></gate>\n</livearea>\n", encoding="utf-8")
    return d


def build(root, ps2, sdk, jobs):
    env = py_env(root, ps2)
    env["VITASDK"] = posix(sdk)
    env["PATH"] = str(sdk / "bin") + os.pathsep + env["PATH"]
    out = root / "vpk"
    out.mkdir(exist_ok=True)
    vpk = out / "iidx16vita.vpk"
    if vpk.is_file():
        os.replace(vpk, out / "iidx16vita_anterior.vpk")
    env.update(BDIR=posix(root / "build"), VPK_OUT=posix(out), VITA_VPK=vpk.name, VITA_SCE_SYS=posix(live_area(root)), VITA_TITLE="beatmania IIDX 16 MEGAMIX",
               VITA_VPK_DATA="|".join("%s=%s" % (posix(root / a), b) for a, b in (
                   ("megamix/vita/megamix", "megamix"), ("work/discmap.txt", "discmap.txt"), ("work/iso_meta.bin", "iso_meta.bin"))),
               VITA_TITLE_ID="PSRC00017", HOME=env.get("HOME") or posix(Path.home()))
    say("  compilando (da primeira vez, de 10 a 40 minutos) ...")
    t0 = time.time()
    run(["bash", "mk/build.sh", "--pack", MMX, "vita", jobs], cwd=ps2, env=env, log=root / "logs" / "compilar.log", what="a compilacao")
    if not vpk.is_file() or vpk.stat().st_size < 1 << 20:
        die("o VPK nao foi gerado (saida completa: %s)" % posix(root / "logs" / "compilar.log"))
    say("  VPK pronto em %d min: %s (%.1f MB)" % ((time.time() - t0) / 60, posix(vpk), vpk.stat().st_size / 1e6))
    return vpk


# ------------------------------------------------------------------------------------------------ 8. to the Vita
def copy(p, q):
    n, done, said, t0 = p.stat().st_size, 0, 0, time.time()
    try:
        with open(p, "rb") as f, open(q, "wb") as o:
            while blk := f.read(4 << 20):
                o.write(blk)
                done += len(blk)
                if n > 1 << 30 and done * 10 // n > said:
                    said = done * 10 // n
                    say("    %s: %d%% (%.0f MB/s)" % (p.name, said * 10, done / 1e6 / max(0.1, time.time() - t0)))
    except OSError as e:
        q.unlink(missing_ok=True)
        die("a copia de %s parou: %s%s" % (p.name, e, "\n    Um cartao em FAT32 nao aceita arquivos de mais de 4 GB: formate em exFAT." if done >= (4 << 30) - (8 << 20) else ""))


def to_vita(root, done, vpk, drive):
    """The VPK (it has the prepared game inside) and the disc image: nothing else goes to the Vita."""
    if not drive:
        say("  para copiar o VPK e a ISO (4,4 GB): ligue o Vita no USB (VitaShell) e rode de novo com  --vita G:")
        return
    top = Path(drive + "/" if re.fullmatch(r"[A-Za-z]:", drive) else drive)
    if not (top / "data").is_dir() and not (top / "app").is_dir():
        die("%s nao parece o cartao do Vita (falta a pasta data)" % drive)
    dst, todo = top / "data" / "BM16", []
    q = dst / vpk.name
    if not q.is_file() or q.stat().st_size != vpk.stat().st_size or sha(q) != sha(vpk):
        todo.append((vpk, q))
    if in_folder(root, dst / "disc"):
        say("  disco: o Vita ja tem os arquivos dele na pasta disc")
    elif any(p.suffix.lower() == ".iso" and p.stat().st_size == ISO_BYTES for p in (dst.iterdir() if dst.is_dir() else ())):
        say("  disco: a ISO ja esta no Vita")
    else:
        todo.append((the_iso(done), dst / "EMPRESS.iso"))
    need = sum(p.stat().st_size - (q.stat().st_size if q.is_file() else 0) for p, q in todo)
    if need > shutil.disk_usage(top).free - (100 << 20):                           # the VPK's contents too, when it is installed
        die("faltam %.1f GB livres no cartao do Vita" % ((need + (100 << 20) - shutil.disk_usage(top).free) / 1e9 + 0.05))
    if todo:
        say("  copiando %s (%.1f GB) para %s ..." % (" e ".join(q.name for _, q in todo), sum(p.stat().st_size for p, _ in todo) / 1e9, posix(dst)))
    for p, q in todo:
        q.parent.mkdir(parents=True, exist_ok=True)
        tmp = q.with_name(q.name + ".parte")
        copy(p, tmp)
        os.replace(tmp, q)
    say("  pronto: no VitaShell, instale ux0:data/BM16/%s (depois de instalado, pode apagar esse arquivo)" % vpk.name)
    if (dst / "megamix" / "image.elf").is_file():
        say("  a pasta ux0:data/BM16/megamix veio de uma versao antiga: dela, so os arquivos .cfg ainda sao usados")


def main():
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("-h", "--help", action="store_true")
    ap.add_argument("--iso"); ap.add_argument("--pasta"); ap.add_argument("--vita")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    ap.add_argument("--ate", type=int, default=TOTAL)
    ap.add_argument("--conferir", action="store_true"); ap.add_argument("--sem-conferir-iso", action="store_true")
    ap.add_argument("--guardar-base", action="store_true")
    a = ap.parse_args()
    if a.help:
        say(__doc__)
        return
    root = Path(a.pasta or ("C:/iidx16vita" if WIN else Path.home() / "iidx16vita")).resolve()
    if re.search(r"[^\w/\\:.-]", str(root), re.ASCII):
        die("a pasta de trabalho nao pode ter espacos nem acentos: %s" % root)
    root.mkdir(parents=True, exist_ok=True)
    say("beatmania IIDX 16 Vita - pasta de trabalho: %s" % posix(root))

    def upto(n):
        if n >= a.ate:
            say("\nParado depois da etapa %d, como pedido." % n)
            sys.exit(0)
    step(1, "ferramentas")
    sdk = check_tools(root)
    if a.conferir:
        return
    upto(1)
    done = Done(root)
    step(2, "PS2RC")
    ps2 = get_ps2rc(root, done, sdk)
    upto(2)
    step(3, "disco")
    disc = get_disc(root, ps2, done, a.iso, not a.sem_conferir_iso)
    upto(3)
    step(4, "partes geradas do disco")
    from_disc(root, ps2, done, disc)
    upto(4)
    step(5, "EMPRESS MEGAMIX")
    elf = megamix(root, done, disc, a.guardar_base)
    upto(5)
    step(6, "traducao")
    translate(root, ps2, done, elf)
    upto(6)
    step(7, "VPK")
    vpk = build(root, ps2, sdk, a.jobs)
    upto(7)
    step(8, "copia para o Vita")
    to_vita(root, done, vpk, a.vita)
    say("\n=== PRONTO: %s" % posix(vpk))
    say("    No Vita: instale esse VPK e ponha a ISO em ux0:data/BM16/. So isso: a pasta de saves e criada pelo jogo.")
    say("    O Vita tambem precisa do libshacccg.suprx (procure por ShaRKBR33D) e do HENkaku/Enso.")


if __name__ == "__main__":
    main()
