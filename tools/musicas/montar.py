#!/usr/bin/env python3
"""montar.py - puts the song converters together: converter_musicas.py and song_converter.py (the same program in English).

    python3 tools/musicas/montar.py

Each is one file that needs only Python: preparo.py + musicas.py + conversor.py + the runtime in tools/megamix/runtime. The English
one is made from the Portuguese one with the table in ingles.py. Run this after a change to any of them.
"""
import base64, gzip, hashlib, io, os, tarfile
import ingles

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))


def text(name):
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        return f.read()


def runtime():
    """The files of tools/megamix/runtime as one line of text; the same bytes every time."""
    d, raw = os.path.join(REPO, "tools", "megamix"), io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for line in open(os.path.join(d, "runtime.sha256")):
            want, name = line.split()
            data = open(os.path.join(d, "runtime", name), "rb").read()
            assert hashlib.sha256(data).hexdigest() == want, name
            m = tarfile.TarInfo(name)
            m.size = len(data)
            t.addfile(m, io.BytesIO(data))
    return 'DATA = "%s"' % base64.b64encode(gzip.compress(raw.getvalue(), 9, mtime=0)).decode()


def rep(t, x, y):
    assert t.count(x) == 1, x
    return t.replace(x, y)


data, c = runtime(), text("conversor.py")
a, b = (s[:s.index("def main():")] for s in (text("preparo.py"), text("musicas.py")))
a = rep(a, '        if rel.split("/")[0] in skip_top or','        if rel in SKIP or rel.split("/")[0] in skip_top or')
a = rep(a, '+ "\\n".join(amap) + "\\n"','+ "\\n".join(amap + EXTRA) + "\\n"')
b = rep(b, """die("falta a ISO do %s (python3 megamix_musicas.py \\"D:/caminho/disco.iso\\" numeros...)" % DISCS.get(src, src))""","""die("preciso da ISO do %s de novo: ela mudou de lugar?" % DISCS.get(src, src))""")
doc = '''"""converter_musicas.py - musicas dos seus outros discos de beatmania IIDX (PS2) no port do IIDX 16 para o Vita.

  python3 converter_musicas.py                                    pergunta tudo, passo a passo
  python3 converter_musicas.py --lista "D:/PREMIUM BEST.iso"      so mostra as musicas do disco
  python3 converter_musicas.py --empress "D:/EMPRESS.iso" --disco "D:/PREMIUM BEST.iso" --musicas 86 94 --vita G:

Precisa so do Python 3.11 ou mais novo e da internet na primeira vez. As ISOs sao lidas no seu PC e nunca alteradas; tem que ser
copias exatas dos seus discos. O resultado, a pasta musicas, e feito dos seus discos: e so para voce.
"""
'''
out = doc + data + '\n' + a + '\n' + b + '\nSKIP, EXTRA = set(), []\n' + c + '\n\nif __name__ == "__main__":\n    run()\n'
for name, src in (("converter_musicas.py", out), ("song_converter.py", ingles.english(out))):
    compile(src, name, "exec")
    with open(os.path.join(REPO, name), "w", encoding="utf-8", newline="\n") as f:
        f.write(src)
    print("ok: %s (%d KB)" % (name, len(src) // 1024))
