import urllib.error


# ---------------------------------------------------------------------------------------------------- the converter
# Joined after preparo.py and musicas.py (without their main): songs of the player's other discs as a folder for the
# Vita, <data>/BM16/musicas/, read by any VPK of this port. Nothing is compiled.
EMPRESS_BYTES, EMPRESS_SHA256 = ISO_BYTES, ISO_SHA256
PROGRAM = "SLPM_552.21"
SKIP_OUT = {"README.txt", "README-ja.txt", "README-ko.txt", "PATCHES.md"} | MISSING_CFG
LIST = "musicas.txt"


def iso_files(path):
    """(sector, bytes, path) of every file of an ISO 9660 image."""
    out = []
    with open(path, "rb") as f:
        f.seek(16 * SECTOR)
        pvd = f.read(SECTOR)
        if pvd[:6] != b"\x01CD001":
            die("%s nao e uma ISO comum (esta compactada?)" % path)
        todo, seen = [(struct.unpack_from("<I", pvd, 158)[0], struct.unpack_from("<I", pvd, 166)[0], "")], set()
        while todo:
            lsn, size, top = todo.pop()
            if lsn in seen or size > 1 << 22:
                continue
            seen.add(lsn)
            f.seek(lsn * SECTOR)
            d = f.read(size)
            for s in range(0, len(d), SECTOR):
                p = s
                while p + 34 <= min(s + SECTOR, len(d)) and d[p] >= 34:
                    n, at, size2 = d[p + 32], struct.unpack_from("<I", d, p + 2)[0], struct.unpack_from("<I", d, p + 10)[0]
                    name = d[p + 33:p + 33 + n]
                    if name not in (b"\0", b"\1"):
                        rel = top + name.decode("ascii", "replace").split(";")[0].rstrip(".")
                        if d[p + 25] & 2:
                            todo.append((at, size2, rel + "/"))
                        else:
                            out.append((at, size2, rel))
                    p += d[p]
    return sorted(out)


class RealIso(VirtualIso):
    """The ISO file itself, with what make_outputs asks: which file of the disc a place belongs to."""

    def __init__(self, path):
        self.path, self.disc = Path(path), os.path.abspath("/disco")
        self.size = self.path.stat().st_size
        self.parts = [(lsn * SECTOR, n, os.path.join(self.disc, *rel.split("/")), 0) for lsn, n, rel in iso_files(path) if n]

    def open(self, mode="rb"):
        return open(self.path, "rb")

    def __fspath__(self):
        return "<%s>" % self.path.name


def clean(text):
    """A path as people paste or drag it: quotes, \\ before spaces, /e/... of MSYS2."""
    t = text.strip()
    if len(t) > 1 and t[0] == t[-1] and t[0] in "\"'":
        t = t[1:-1]
    if not os.path.exists(t):
        u = re.sub(r"\\([ ()&'\[\]+,;!])", r"\1", t)
        m = re.match(r"/([A-Za-z])(/.*)?$", u)
        if not os.path.exists(u) and m and os.name == "nt":
            u = "%s:%s" % (m[1].upper(), m[2] or "/")
        t = u
    return t


def ask(text):
    try:
        return input(text).strip()
    except EOFError:
        die("faltou responder: %s" % text.strip())


def ask_iso(text):
    while True:
        t = clean(ask(text))
        if not t:
            return None
        if os.path.isfile(t):
            return Path(t).resolve()
        say("  nao achei esse arquivo: %s" % t)


def stamp(p):
    s = p.stat()
    return [str(p), s.st_size, int(s.st_mtime)]


def check_empress(iso, st):
    if st.get("empress") == stamp(iso):
        say("  ISO do EMPRESS: ja conferida")
        return
    if iso.stat().st_size != EMPRESS_BYTES or not any(r == PROGRAM for _, _, r in iso_files(iso)):
        die("%s nao e o disco 1 do beatmania IIDX 16 EMPRESS + PREMIUM BEST, versao 1.02 (SLPM-55221)" % iso.name)
    if check_iso(RealIso(iso)) != EMPRESS_SHA256:
        die("a ISO do EMPRESS difere da copia conhecida: gere-a de novo a partir do disco")
    st["empress"] = stamp(iso)


def which_disc(rel, iso):
    """The package of a disc, by the size of its image (the builder checks the whole of it when it reads the songs)."""
    for d in rel.info["discs"]:
        if d["kind"] != "base" and d["iso"]["bytes"] == iso.stat().st_size:
            return json.loads(rel.zip.read(d["recipes"]["append"]))["package"]["source"]
    names = ", ".join(sorted(DISCS.values()))
    die("%s nao foi reconhecida. Precisa ser uma copia exata do disco original de um destes: %s" % (iso.name, names))


def show_songs(rel, src):
    rows = song_rows(rel, src)
    say("\n%s (%d musicas)" % (DISCS.get(src, src), len(rows)))
    for k, v in rows.items():
        say("%5d  %-34s %5.0f MB" % (k, v[0], v[2] / 1e6))
    return rows


def choose(rel, src, words):
    rows = song_rows(rel, src)
    if [w.lower() for w in words] == ["todas"]:
        return sorted(rows)
    return with_peers(rel, src, pick(rows, words))


def write_folder(mm, dst, count):
    """<folder>/BM16/musicas: what goes to the Vita. The list is the last file: without it the game knows that a copy stopped."""
    src = mm / "vita"
    if dst.exists():
        shutil.rmtree(dst)
    dst.mkdir(parents=True)
    for p in sorted((src / "megamix").rglob("*")):
        rel = p.relative_to(src)
        if p.is_file() and p.name not in SKIP_OUT and rel.parts[1] != "licenses":
            (dst / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(p), dst / rel)
    (dst / "disc").mkdir()
    for p in sorted((src / "disc").glob("*.DAT")):
        shutil.move(str(p), dst / "disc" / p.name)
    shutil.rmtree(src)
    main = [p for p in sorted(dst.rglob("*")) if p.is_file() and (p.stat().st_size > 65536 or p.name == "assets.txt")]
    text = "ps2rc-musicas 1 %d\n" % count + "".join("f %d %s\n" % (p.stat().st_size, p.relative_to(dst).as_posix()) for p in main) + "fim\n"
    if len(text) > 16000:
        big = [p for p in main if p.suffix == ".DAT" or p.name in ("image.elf", "assets.txt")]
        text = "ps2rc-musicas 1 %d\n" % count + "".join("f %d %s\n" % (p.stat().st_size, p.relative_to(dst).as_posix()) for p in big)[:15000].rsplit("\n", 1)[0] + "\nfim\n"
    (dst / LIST).write_bytes(text.encode("utf-8"))
    return sum(p.stat().st_size for p in dst.rglob("*") if p.is_file())


def card(drive):
    t = clean(drive)
    top = Path(t + "/" if re.fullmatch(r"[A-Za-z]:", t) else t)
    if not (top / "data").is_dir():
        die("%s nao parece o cartao do Vita (falta a pasta data). O VitaShell esta no modo USB?" % drive)
    return top / "data" / "BM16"


def to_card(src, drive):
    top = card(drive)
    dst = top / "musicas"
    files = [p for p in sorted(src.rglob("*")) if p.is_file() and p.name != LIST]
    say("comparando com o Vita ...")
    todo = [p for p in files if not same_file(p, dst / p.relative_to(src))]
    keep = {p.relative_to(src).as_posix() for p in files} | {LIST}
    old = [p for p in (dst.rglob("*") if dst.is_dir() else ()) if p.is_file() and p.relative_to(dst).as_posix() not in keep]
    need = sum(p.stat().st_size for p in todo) - sum(p.stat().st_size for p in old)
    free = shutil.disk_usage(top.parent).free
    if need + (64 << 20) > free:
        die("nao cabe no cartao do Vita: precisa de %.0f MB, livres %.0f MB. Escolha menos musicas" % (need / 1e6, free / 1e6))
    say("  copiando %d arquivos (%.0f MB) para %s ..." % (len(todo), sum(p.stat().st_size for p in todo) / 1e6, dst))
    dst.mkdir(parents=True, exist_ok=True)
    (dst / LIST).unlink(missing_ok=True)                     # from here to the end the folder is not whole
    for p in old:                                             # only of this folder, which this program wrote
        p.unlink()
    for p in todo:
        q = dst / p.relative_to(src)
        q.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p, q)
        if q.stat().st_size != p.stat().st_size:
            die("copia incompleta: %s" % q)
        if p.stat().st_size > 4 << 20:
            say("    %s" % p.name)
    shutil.copyfile(src / LIST, dst / LIST)
    say("OK: no Vita. Os saves e as opcoes nao foram tocados. Espere a luz do Vita parar antes de tirar o cabo.")


def convert(root, mm, rel, builder, M, empress, choice, isos):
    global say
    base, files = mm / "base", payload()
    iso0 = RealIso(empress)
    say("\n[2/4] base do MEGAMIX")
    try:
        build_base(builder, iso0, base)
    except (ValueError, OSError) as e:
        die("o construtor do MEGAMIX parou: %s" % e)
    install_runtime(base, files)
    say("\n[3/4] musicas")
    bundle = builder / "release.mmr"
    for src, sids in choice.items():
        state = json.loads((base / ".megamix" / "installed.json").read_text(encoding="utf-8"))
        rows = song_rows(rel, src)
        say("  %s: %d musicas (%.0f MB)" % (DISCS.get(src, src), len(sids), sum(rows[s][2] for s in sids) / 1e6))
        try:
            make_pack(M, rel, bundle, src, sids, isos.get(src), mm, state)
        except (ValueError, OSError) as e:
            die("nao consegui ler as musicas do %s: %s\n    Se fala em SHA256, a ISO nao e uma copia exata do disco original." % (DISCS.get(src, src), e))
    wanted = {(k, s) for k, v in choice.items() for s in v}
    real = M.indexed_songs
    M.indexed_songs = lambda st: [r for r in real(st) if r["source"] == "id" or (r["source"], r["sid"]) in wanted]
    state = json.loads((base / ".megamix" / "installed.json").read_text(encoding="utf-8"))
    M.activate_indexes(base, state)
    shown = {(r["source"], r["sid"]) for r in M.indexed_songs(state)}
    M.indexed_songs = real
    for k, s in sorted(wanted - shown):
        say("  aviso: %s nao entra na lista: o MEGAMIX considera que o EMPRESS ja tem essas partituras" % song_rows(rel, k)[s][0])
    if not shown - {(r["source"], r["sid"]) for r in real(state) if r["source"] == "id"}:
        die("nenhuma das musicas escolhidas entra na lista")
    say("\n[4/4] lista do jogo e arquivos para o Vita")
    out, wasm = mm / "out", mm / "megamix_image.wasm"
    if out.exists():
        shutil.rmtree(out)
    wasm.write_bytes(files["megamix_image.wasm"])
    run_image(mm, base, out, wasm)
    base_files = set(state["packages"]["id"]["files"])
    if (mm / "vita").exists():
        shutil.rmtree(mm / "vita")
    del EXTRA[:]
    SKIP.clear()
    for k in state["packages"]:
        if k != "id":
            write_dats(mm, k, set(choice.get(k, [])), base_files, EXTRA, SKIP)
    if not choice or not (mm / "vita" / "disc").is_dir():
        die("nenhuma musica convertida")
    talk, say = say, lambda *t: None                         # its messages are about building the VPK
    try:
        make_outputs(root, builder, base, out, files, iso0)
        vita_program(root, out)
    finally:
        say = talk
    return len(wanted & shown)


WORK = "iidx16musicas"
BASE_NEEDS = 5100000000                                      # the base (4.3 GB) and what is made while it is built


def tops():
    """The drives of the PC (Windows), or the home folder."""
    if os.name != "nt":
        return [Path.home()]
    return [Path(c + ":/") for c in "CDEFGHIJKLMNOPQRSTUVWXYZAB" if os.path.isdir(c + ":/")]


def free_in(p):
    while not p.exists() and p != p.parent:
        p = p.parent
    try:
        return shutil.disk_usage(p).free
    except OSError:
        return 0


def work_folder(ask_it):
    """Where to work: the folder of an earlier run, or the drive that this program is on, or the one that the player says."""
    mine = Path(os.path.abspath(sys.argv[0])).anchor if os.name == "nt" else Path.home()
    places = [Path(mine)] + [t for t in tops() if t != Path(mine)]
    for t in places:
        for n in ("iidx16musicas", "iidx16songs"):
            if (t / n / "megamix" / "base" / "megamix-package.json").is_file() or (t / n / "BM16" / "musicas" / LIST).is_file():
                return t / n
    p = places[0] / WORK
    while ask_it and free_in(p) < BASE_NEEDS:
        say("A conversao precisa de uns 5 GB livres no PC, e em %s so ha %.1f GB. Livres em cada disco:" % (p.parent, free_in(p) / 1e9))
        for t in places:
            say("  %-8s %.1f GB" % (t, free_in(t) / 1e9))
        t = clean(ask("Em que disco ou pasta trabalhar? Escreva a letra ou o caminho, por exemplo E:\n> "))
        if not t:
            continue
        t = Path(t + ":/" if re.fullmatch("[A-Za-z]", t) else t + "/" if re.fullmatch("[A-Za-z]:", t) else t)
        if not t.is_dir():
            say("  nao achei essa pasta: %s" % t)
            continue
        p = t / WORK
    return p


def main():
    if os.name == "nt":
        for s in (sys.stdout, sys.stderr):
            try:
                s.reconfigure(encoding="utf-8", errors="replace")
            except (AttributeError, ValueError):
                pass
    if sys.version_info < (3, 11):
        die("este programa precisa do Python 3.11 ou mais novo (aqui: %d.%d): https://www.python.org/downloads/" % sys.version_info[:2])
    ap = argparse.ArgumentParser(description="Converte musicas dos seus outros discos de beatmania IIDX (PS2) para o port do IIDX 16 no Vita. "
                                 "Sem nenhuma opcao, ele pergunta tudo.")
    ap.add_argument("--empress", metavar="ISO", help="a ISO do disco 1 do IIDX 16 EMPRESS + PREMIUM BEST")
    ap.add_argument("--disco", metavar="ISO", help="a ISO do disco de onde vem as musicas")
    ap.add_argument("--musicas", nargs="+", metavar="N", help="numeros (ou nomes) das musicas, ou: todas. Somam-se as escolhidas antes")
    ap.add_argument("--lista", metavar="ISO", help="so mostra as musicas desse disco")
    ap.add_argument("--vita", metavar="G:", help="copia o resultado para o Vita ligado por USB")
    ap.add_argument("--recomecar", action="store_true", help="esquece as musicas escolhidas antes, de todos os discos")
    ap.add_argument("--pasta", metavar="PASTA",
                    help="pasta de trabalho, com uns 5 GB livres (padrao: uma pasta iidx16musicas no disco onde esta este programa)")
    a = ap.parse_args()
    asked = not (a.empress or a.disco or a.musicas or a.lista or a.vita)
    root = Path(clean(a.pasta)) if a.pasta else work_folder(asked)
    mm, result = root / "megamix", root / "BM16" / "musicas"
    if a.vita and not a.disco:
        if not (result / LIST).is_file():
            die("nada para copiar: converta as musicas antes")
        to_card(result, a.vita)
        return
    mm.mkdir(parents=True, exist_ok=True)
    state_file = root / "estado.json"
    try:
        st = json.loads(state_file.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        st = {}
    if a.recomecar:
        st.pop("escolha", None)

    def save():
        state_file.write_text(json.dumps(st, indent=1), encoding="utf-8")
    say("Conversor de musicas do beatmania IIDX 16 para o Vita - pasta de trabalho: %s\n" % root)
    say("[1/4] discos")
    builder = get_builder(mm)
    M = load_builder(builder)
    rel = Release(builder / "release.mmr")
    if a.lista:
        p = Path(clean(a.lista))
        if not p.is_file():
            die("ISO nao encontrada: %s" % p)
        show_songs(rel, which_disc(rel, p))
        return
    empress = Path(clean(a.empress)) if a.empress else Path(st["empress"][0]) if st.get("empress") else None
    if empress is None or not empress.is_file():
        if a.empress or not asked:
            die("diga onde esta a ISO do EMPRESS:  --empress \"C:/caminho/EMPRESS.iso\"")
        empress = ask_iso("Arraste para ca a ISO do EMPRESS (disco 1) e aperte Enter:\n> ")
        if empress is None:
            die("sem a ISO do EMPRESS nao da para continuar")
    empress = empress.resolve()
    check_empress(empress, st)
    save()
    choice, isos = {k: list(v) for k, v in st.get("escolha", {}).items()}, {}
    if asked:
        while True:
            for k, v in choice.items():
                say("  ja escolhidas do %s: %s" % (DISCS.get(k, k), ", ".join(song_rows(rel, k)[s][0] for s in v)))
            p = ask_iso("\nArraste a ISO do disco com as musicas novas e aperte Enter%s:\n> " % (" (so Enter: continuar com as escolhidas)" if choice else ""))
            if p is None:
                if choice:
                    break
                continue
            src = which_disc(rel, p)
            show_songs(rel, src)
            words = re.split(r"[\s,;]+", ask("\nNumeros das musicas, separados por espaco (ou: todas):\n> "))
            words = [w for w in words if w]
            bad = [w for w in words if w.lower() != "todas" and not (w.isdigit() and int(w) in song_rows(rel, src))]
            if bad or not words:
                say("  nao entendi: %s" % " ".join(bad or ["(vazio)"]))
                continue
            new = choose(rel, src, words)
            if set(choice.get(src, [])) - set(new) and ask("\nManter tambem as ja escolhidas desse disco? (S/n) ").lower() not in ("n", "nao"):
                new = sorted({*choice[src], *new})
            choice[src], isos[src] = new, p
            if ask("\nMais algum disco? (s/N) ").lower() not in ("s", "sim"):
                break
    else:
        if not a.disco or not a.musicas:
            die("diga a ISO do disco e as musicas:  --disco \"D:/PREMIUM BEST.iso\" --musicas 86 94     (--lista ISO mostra os numeros)")
        p = Path(clean(a.disco)).resolve()
        if not p.is_file():
            die("ISO nao encontrada: %s" % p)
        src = which_disc(rel, p)
        choice[src], isos[src] = sorted({*choice.get(src, []), *choose(rel, src, a.musicas)}), p    # --recomecar: only these
    paths = st.setdefault("isos", {})
    for k, p in isos.items():
        paths[k] = str(p)
    for k in choice:
        if k not in isos and os.path.isfile(paths.get(k, "")):
            isos[k] = Path(paths[k])
    songs = sum(song_rows(rel, k)[s][2] for k, v in choice.items() for s in v)
    have = (mm / "base" / "megamix-package.json").is_file()
    need = (0 if have else 4500 << 20) + 2 * songs + (300 << 20)
    free = shutil.disk_usage(root).free
    say("\n  %d musicas, %.0f MB no Vita; espaco em %s: precisa de %.1f GB, livres %.1f GB" % (sum(map(len, choice.values())), songs / 1e6, root, need / 1e9, free / 1e9))
    if need > free:
        die("falta espaco em %s: escolha menos musicas, ou use --pasta para trabalhar em outro disco (por exemplo --pasta E:/iidx16musicas)" % root)
    n = convert(root, mm, rel, builder, M, empress, choice, isos)
    size = write_folder(mm, result, n)
    st["escolha"] = choice
    save()
    say("\nOK: %d %s em %s (%.0f MB)" % (n, "musica pronta" if n == 1 else "musicas prontas", result, size / 1e6))
    drive = a.vita
    while asked and not drive:
        drive = ask("\nPara copiar agora, ligue o Vita no USB (VitaShell) e escreva a letra dele, por exemplo G:\n(so Enter: copiar depois)\n> ")
        if not drive:
            break
        t = clean(drive + ":" if re.fullmatch("[A-Za-z]", drive) else drive)
        drive = t if (Path(t + "/" if re.fullmatch(r"[A-Za-z]:", t) else t) / "data").is_dir() else ""
        if not drive:
            say("  %s nao parece o cartao do Vita (falta a pasta data). O VitaShell esta no modo USB?" % t)
    if drive:
        to_card(result, drive)
    else:
        say("Copie a pasta musicas para ux0:data/BM16/ no Vita, ou rode este programa com  --vita G:")
    say("Para voltar a ter so as musicas do EMPRESS, apague a pasta ux0:data/BM16/musicas.")
    say("A pasta %s (4,3 GB) so serve para converter mais musicas depois: pode apagar." % (mm / "base"))


def run():
    code = 0
    try:
        main()
    except SystemExit as e:
        code = e.code
    except KeyboardInterrupt:
        say("\ninterrompido: rode de novo, ele continua de onde da")
        code = 1
    except urllib.error.URLError as e:
        say("ERRO: nao consegui baixar da internet (%s). Confira a conexao e rode de novo" % e)
        code = 1
    if os.name == "nt" and len(sys.argv) == 1 and sys.stdin and sys.stdin.isatty():    # opened with a double click: the window stays
        try:
            input("\nEnter para fechar ")
        except (EOFError, KeyboardInterrupt):
            pass
    sys.exit(code)
