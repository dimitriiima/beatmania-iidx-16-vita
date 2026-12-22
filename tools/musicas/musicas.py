# Adds chosen songs of the player's other IIDX discs. Source only: it is joined to the helpers of preparo.py (without
# its main) when the command is packed.
# ---------------------------------------------------------------------------------------------------- added songs
DISCS = {"pb": "PREMIUM BEST", "djt": "DJ TROOPERS", "gold": "GOLD", "distorted": "DistorteD", "happysky": "HAPPY SKY",
         "red": "IIDX RED", "tenth": "10th style", "ninth": "9th style", "eighth": "8th style", "seventh": "7th style",
         "sixth": "6th style", "fifth": "5th style", "fourth": "4th style", "third": "3rd style", "usa": "beatmania USA"}
MISSING_CFG = {"launcher.cfg", "launcher.cfg.pending", "debug.cfg", "port_options.cfg"}   # the player's own: never copied


def load_builder(builder):
    sys.path.insert(0, str(builder))
    import megamix as M
    return M


class Release:
    def __init__(self, path):
        self.zip = zipfile.ZipFile(path)
        self.info = json.loads(self.zip.read("release.json"))
        self.cache = {}

    def recipe(self, src):
        if src not in self.cache:
            for d in self.info["discs"]:
                name = d["recipes"].get("append") if d["kind"] != "base" else d["recipes"]["host"]
                if name in self.cache:
                    continue
                r = json.loads(self.zip.read(name))
                self.cache[name] = r
                self.cache[r["package"]["source"]] = (d, name, r)
                if r["package"]["source"] == src:
                    break
        if src not in self.cache:
            die("disco desconhecido: %s" % src)
        return self.cache[src]

    def song_text(self, recipe, name):
        row = recipe["files"][name]
        if row["op"] != "blob":
            die("descricao de musica inesperada: %s" % name)
        return self.zip.read("blobs/" + row["blob"]).decode("utf-8")


def refs(text):
    return {w[1:] for l in text.splitlines() for w in l.split() if w.startswith("/a/")}


def song_rows(rel, src):
    """sid -> name, folder, bytes, its 'a/' files that the EMPRESS disc does not have"""
    base = set(rel.recipe("id")[2]["package"]["files"])
    r = rel.recipe(src)[2]
    p, out = r["package"], {}
    for s in p["songs"]:
        t = rel.song_text(r, "songs/%s/%s/song.txt" % (s["style"], s["dir"]))
        own = sorted(n for n in refs(t) if n not in base)
        name = next((l[5:].strip() for l in t.splitlines() if l.startswith("name ")), s["dir"])
        out[s["sid"]] = (name, s["style"].replace("_", " "), sum(p["files"][n]["bytes"] for n in own), own)
    return out


def with_peers(rel, src, sids):
    """versions of one song that the mod keeps together"""
    sel = rel.recipe("id")[2]["package"].get("selection") or {}
    keys, todo = set(), ["%s:%d" % (src, s) for s in sids]
    while todo:
        k = todo.pop()
        if k in keys:
            continue
        keys.add(k)
        todo += [q for q in sel.get(k, {}).get("peers", []) if q.startswith(src + ":")]
        todo += [q for q, v in sel.items() if q.startswith(src + ":") and k in v.get("peers", [])]
    return sorted(int(k.split(":")[1]) for k in keys)


def pick(rows, words):
    out = set()
    for w in words:
        if re.fullmatch(r"\d+", w) and int(w) in rows:
            out.add(int(w))
            continue
        hit = [k for k, v in rows.items() if v[0].lower() == w.lower()] or [k for k, v in rows.items() if w.lower() in v[0].lower()]
        if len(hit) != 1:
            die("musica %r: %s. Use o numero (veja --lista)" % (w, "nao encontrada" if not hit else "ha mais de uma: " + ", ".join(
                "%d %s" % (k, rows[k][0]) for k in hit)))
        out.add(hit[0])
    return out


def make_pack(M, rel, bundle, src, sids, iso, mm, state):
    """An append pack with the files of the chosen songs only: the same builder, recipe and SHA-256 checks."""
    d, rname, r = rel.recipe(src)
    rows = song_rows(rel, src)
    keep = {n for s in sids for n in rows[s][3]}
    have = state["packages"].get(src)
    if have and all(n in have["files"] for n in keep) and all((mm / "base" / n).is_file() for n in keep):
        say("  os arquivos dessas musicas ja estao no PC")
        return
    if iso is None:
        die("falta a ISO do %s (python3 megamix_musicas.py \"D:/caminho/disco.iso\" numeros...)" % DISCS.get(src, src))
    p = json.loads(json.dumps(r["package"]))
    old = {n for n in have["files"] if n.startswith("a/")} if have else set()
    keep |= {n for n in old if n in p["files"]}
    files = {n: v for n, v in p["files"].items() if not n.startswith("a/") or n in keep}
    p["files"] = files
    p["content_id"] = M.content_id(p)
    r2 = dict(r, package=p, files={n: v for n, v in r["files"].items() if n in files})
    small = mm / ("musicas-%s.mmr" % src)
    with zipfile.ZipFile(bundle) as a, zipfile.ZipFile(small, "w", zipfile.ZIP_STORED) as b:
        for n in a.namelist():
            b.writestr(n, json.dumps(r2) if n == rname else a.read(n))
    pack = mm / ("pack-" + src)
    stage = mm / ("." + pack.name + ".megamix-incomplete")
    if pack.exists():
        shutil.rmtree(pack)
    if stage.exists():
        try:
            job = json.loads((stage / "build-journal.json").read_text())
        except (OSError, ValueError):
            job = {}
        if job.get("recipe") != M.hash_bytes(M.canonical(r2)):
            shutil.rmtree(stage)
    say("  lendo a ISO (a conferencia do disco inteiro leva 1-2 min) ...")
    M._build(iso, pack, small, "console", lambda m: say("    " + m), None)
    M.folder_presentation.same_song_payload = lambda a, b: True      # the same retail disc with other songs chosen
    M.install(pack, mm / "base", lambda m: say("    " + m))
    shutil.rmtree(pack)
    small.unlink()


def write_dats(mm, src, sids, base_files, extra, skip):
    """One file per song for the Vita (the game's files back to back, on 2 KB sectors)."""
    base = mm / "base"
    state = json.loads((base / ".megamix" / "installed.json").read_text(encoding="utf-8"))
    p = state["packages"][src]
    out = mm / "vita" / "disc"
    out.mkdir(parents=True, exist_ok=True)
    total, seen = 0, set()
    for s in p["songs"]:
        folder = "songs/%s/%s/" % (s["style"], s["dir"])
        mine = sorted(n for n in p["files"] if n.startswith(folder))
        skip.update(mine)
        if s["sid"] not in sids:
            continue
        mine = [n for n in mine if "/ui/" not in n]
        names = mine + sorted(n for n in refs((base / folder / "song.txt").read_text(encoding="utf-8")) if n not in base_files)
        dat = "MMX_%s_%03d.DAT" % (src.upper(), s["sid"])
        at, tmp = 0, out / (dat + ".tmp")
        with open(tmp, "wb") as f:
            for n in names:
                f.write(b"\0" * (-at % SECTOR))
                at += -at % SECTOR
                data = (base / n).read_bytes()
                f.write(data)
                if n not in seen:
                    seen.add(n)
                    extra.append("%s\t%s\t%d\t%d" % (n, dat, at, len(data)))
                at += len(data)
        os.replace(tmp, out / dat)
        total += at
    skip.update(n for n in p["files"] if n.startswith("a/") and n not in base_files)
    return total


def vita_program(root, out):
    """megamix/vita/megamix/image.elf (as the installer does)"""
    vita = root / "megamix" / "vita" / "megamix"
    info = dict(l.split(None, 1) for l in (out / "image.txt").read_text().splitlines() if " " in l)
    write_elf(vita / "image.elf", (out / "image.bin").read_bytes(), int(info["lo"], 16), int(info["entry"], 16), [])
    for n in ("image.bin", "image.txt"):
        (vita / n).unlink()


def same_file(a, b):
    if not b.is_file() or a.stat().st_size != b.stat().st_size:
        return False
    n = a.stat().st_size
    with open(a, "rb") as f, open(b, "rb") as g:
        if n > 32 << 20:                                   # a song: its start and end are enough
            for at in (0, n // 2, n - 65536):
                f.seek(at)
                g.seek(at)
                if f.read(65536) != g.read(65536):
                    return False
            return True
        return f.read() == g.read()


def copy_to_vita(mm, drive):
    dst = Path(drive.rstrip("/\\") + "/data/BM16") if re.fullmatch(r"[A-Za-z]:[/\\]?", drive) else Path(drive)
    src = mm / "vita"
    if not (dst / "megamix").is_dir() or not (dst / "disc").is_dir():
        die("nao achei a pasta do jogo em %s (Vita ligado por USB no VitaShell?)" % dst)
    if not (src / "megamix" / "image.elf").is_file():
        die("nada para copiar: escolha as musicas antes")
    todo = []
    say("comparando com o Vita ...")
    for top in ("megamix", "disc"):
        for p in sorted((src / top).rglob("*")):
            rel = p.relative_to(src)
            if p.is_file() and p.suffix != ".tmp" and not (top == "megamix" and p.name in MISSING_CFG):
                if not same_file(p, dst / rel):
                    todo.append((p, dst / rel))
    old = [p for p in (dst / "disc").glob("MMX_*.DAT") if not (src / "disc" / p.name).is_file()]
    need = sum(a.stat().st_size - (b.stat().st_size if b.is_file() else 0) for a, b in todo)
    free = shutil.disk_usage(dst).free
    say("  %d arquivos para copiar; espaco: precisa de %.0f MB, livres %.0f MB" % (len(todo), max(need, 0) / 1e6, free / 1e6))
    if need + (64 << 20) > free:
        die("nao cabe no cartao do Vita: escolha menos musicas")
    for a, b in todo:
        b.parent.mkdir(parents=True, exist_ok=True)
        tmp = b.with_name(b.name + ".novo")
        shutil.copyfile(a, tmp)
        if tmp.stat().st_size != a.stat().st_size:
            die("copia incompleta: %s" % b)
        os.replace(tmp, b)
        if a.stat().st_size > 4 << 20:
            say("    %s" % b.name)
    for p in old:
        p.unlink()
        say("    removida do Vita: %s" % p.name)
    say("OK: copiado para %s. As suas opcoes e o save nao foram tocados." % dst)


def main():
    global SKIP, EXTRA
    ap = argparse.ArgumentParser(description="Poe musicas de outros IIDX de PS2 no EMPRESS MEGAMIX do Vita")
    ap.add_argument("args", nargs="*", metavar="ISO / musica", help="a ISO do disco e os numeros (ou nomes) das musicas")
    ap.add_argument("--lista", nargs="?", const="pb", metavar="disco", help="mostra as musicas de um disco (%s)" % ", ".join(DISCS))
    ap.add_argument("--disco", metavar="disco", help="disco das musicas, sem precisar da ISO de novo")
    ap.add_argument("--nenhuma", action="store_true", help="volta a ter so as musicas do EMPRESS")
    ap.add_argument("--vita", metavar="G:", help="copia o que mudou para o Vita ligado por USB")
    ap.add_argument("--root", default="C:/ps2rc_work" if os.path.isdir("C:/ps2rc_work") else "/c/ps2rc_work")
    a = ap.parse_args()
    root = Path(a.root)
    mm = root / "megamix"
    if a.vita:
        copy_to_vita(mm, a.vita)
        return
    builder = get_builder(mm)
    M = load_builder(builder)
    bundle = builder / "release.mmr"
    rel = Release(bundle)
    if a.lista:
        rows = song_rows(rel, a.lista)
        say("%s (%d musicas)\n" % (DISCS[a.lista], len(rows)))
        for k, v in rows.items():
            say("%4d  %-32s %5.0f MB   pasta %s" % (k, v[0], v[2] / 1e6, v[1]))
        return
    base = mm / "base"
    if not (base / ".megamix" / "installed.json").is_file():
        die("a base do MEGAMIX nao existe: rode antes o megamix_prep.py")
    choice_file = mm / "musicas.json"
    choice = json.loads(choice_file.read_text()) if choice_file.is_file() else {}
    words = list(a.args)
    iso = Path(words.pop(0)) if words and re.search(r"\.(iso|bin|img)$", words[0], re.I) else None
    if iso is not None and not iso.is_file():
        die("ISO nao encontrada: %s" % iso)
    state = json.loads((base / ".megamix" / "installed.json").read_text(encoding="utf-8"))
    say("[1/4] escolha")
    if a.nenhuma:
        choice = {}
    elif words:
        src = a.disco
        if iso is not None:
            hit = [d for d in rel.info["discs"] if d["kind"] != "base" and d["iso"]["bytes"] == iso.stat().st_size]
            if not hit:
                die("o tamanho desta ISO nao e de nenhum disco suportado (precisa ser uma copia exata do disco original)")
            src = json.loads(rel.zip.read(hit[0]["recipes"]["append"]))["package"]["source"]
        src = src or "pb"
        rows = song_rows(rel, src)
        sids = with_peers(rel, src, pick(rows, words))
        choice[src] = sids
        for s in sids:
            say("  %3d  %s (%.0f MB)" % (s, rows[s][0], rows[s][2] / 1e6))
        say("[2/4] arquivos das musicas")
        make_pack(M, rel, bundle, src, sids, iso, mm, state)
    else:
        die("diga a ISO e as musicas, por exemplo:  python3 megamix_musicas.py \"D:/PREMIUM BEST.iso\" 86 94     (--lista mostra os numeros)")
    wanted = {(k, s) for k, v in choice.items() for s in v}
    real = M.indexed_songs
    M.indexed_songs = lambda st: [r for r in real(st) if r["source"] == "id" or (r["source"], r["sid"]) in wanted]
    state = json.loads((base / ".megamix" / "installed.json").read_text(encoding="utf-8"))
    M.activate_indexes(base, state)
    shown = {(r["source"], r["sid"]) for r in M.indexed_songs(state)}
    for k, s in sorted(wanted - shown):
        say("  aviso: %s nao entra na lista: o MEGAMIX considera que o EMPRESS ja tem essas partituras" % song_rows(rel, k)[s][0])
    say("[3/4] imagem do jogo com as musicas")
    out, new = mm / "out", mm / "out_novo"
    if new.exists():
        shutil.rmtree(new)
    wasm = mm / "megamix_image.wasm"
    files = payload()
    wasm.write_bytes(files["megamix_image.wasm"])
    run_image(mm, base, new, wasm)
    if out.exists():
        shutil.rmtree(out)
    new.rename(out)
    say("[4/4] arquivos para a traducao e para o Vita")
    base_files = set(state["packages"]["id"]["files"])
    dats = mm / "vita" / "disc"
    if dats.exists():
        shutil.rmtree(dats)
    size = 0
    for k in state["packages"]:
        if k != "id":
            size += write_dats(mm, k, set(choice.get(k, [])), base_files, EXTRA, SKIP)
    lt = read_toml(root / "local.toml")
    iso0 = VirtualIso(lt["games"]["SLPM-55221_v1.02"]["disc"], str(root / "work" / "discmap.txt"), str(root / "work" / "iso_meta.bin"))
    make_outputs(root, builder, base, out, files, iso0)
    vita_program(root, out)
    choice_file.write_text(json.dumps(choice))
    say("  musicas adicionadas: %d (%.0f MB no Vita)" % (len(wanted), size / 1e6))
    say("OK. Agora:")
    say("  bash /c/ps2rc_work/vita/build_vita_megamix.sh          (VPK novo: instale no Vita)")
    say("  python3 megamix_musicas.py --vita G:                    (com o Vita ligado por USB; copia as musicas)")
    say("O VPK e os arquivos andam juntos: faca os dois.")


SKIP, EXTRA = set(), []
main()
