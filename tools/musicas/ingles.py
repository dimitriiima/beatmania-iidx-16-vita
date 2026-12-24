"""The texts of the song converter in English. montar.py uses it; a text that is missing from the table stops it."""
import ast, re

EN = {
"discmap.txt: arquivos sobrepostos (%s)": "discmap.txt: overlapping files (%s)",
"arquivo do disco ausente ou com tamanho diferente: %s": "disc file missing or of another size: %s",
"o disco extraido nao cabe no tamanho da ISO original": "the extracted disc does not fit the size of the original ISO",
"<ISO virtual do EMPRESS>": "<virtual EMPRESS ISO>",
"  builder do MEGAMIX: ja baixado (%s)": "  MEGAMIX builder: already downloaded (%s)",
"  baixando o builder do MEGAMIX (GitHub, 16 MB) ...": "  downloading the MEGAMIX builder (GitHub, 16 MB) ...",
"o download do MEGAMIX veio diferente do esperado: rode de novo": "the MEGAMIX download is not the expected file: run this again",
"o zip do MEGAMIX nao tem megamix.py (%s)": "the MEGAMIX zip has no megamix.py (%s)",
"  builder extraido em %s": "  builder unpacked to %s",
"  conferindo a ISO (SHA-256 de %.1f GB, leva 1-2 min) ...": "  checking the ISO (SHA-256 of %.1f GB, takes 1-2 min) ...",
"  base do MEGAMIX: ja existe (%s)": "  MEGAMIX base: already there (%s)",
"  gerando a base (alvo host) em %s - uns 4,3 GB, %.1f GB livres ...": "  building the base in %s - about 4.3 GB, %.1f GB free ...",
"  base pronta em %.0f s": "  base ready in %.0f s",
"  runtime do PS2RC instalado na base (originais: launcher/*.release)": "  PS2RC runtime installed in the base (originals: launcher/*.release)",
"  baixando o wasmtime (PyPI) ...": "  downloading wasmtime (PyPI) ...",
"nao achei um wheel do wasmtime para esta plataforma": "no wasmtime wheel found for this platform",
"  imagem: ja gerada (%s)": "  image: already made (%s)",
"  rodando o lancador do MEGAMIX (montagem da memoria do jogo) ...": "  running the MEGAMIX launcher (it lays out the game's memory) ...",
"o lancador falhou (codigo %d):\n%s": "the launcher failed (code %d):\n%s",
"o lancador falhou: %s\n%s": "the launcher failed: %s\n%s",
"o lancador nao gerou a imagem:\n%s": "the launcher made no image:\n%s",
"  imagem gerada em %.0f s": "  image made in %.0f s",
"imagem com tamanho inesperado": "image of an unexpected size",
"  entrada da traducao: %s (entry %08x)": "  translation input: %s (entry %08x)",
"  pasta do Vita: %s": "  Vita folder: %s",
"    %d arquivos copiados (%.1f MB) + imagem (%.1f MB); %d arquivos lidos direto do disco original": "    %d files copied (%.1f MB) + image (%.1f MB); %d files read from the original disc",
"disco desconhecido: %s": "unknown disc: %s",
"descricao de musica inesperada: %s": "unexpected song description: %s",
"musica %r: %s. Use o numero (veja --lista)": "song %r: %s. Use its number (see --list)",
"nao encontrada": "not found",
"ha mais de uma: ": "there is more than one: ",
"  os arquivos dessas musicas ja estao no PC": "  the files of these songs are already on the PC",
"preciso da ISO do %s de novo: ela mudou de lugar?": "the %s ISO is needed again: was it moved?",
"  lendo a ISO (a conferencia do disco inteiro leva 1-2 min) ...": "  reading the ISO (checking the whole disc takes 1-2 min) ...",
"nao achei a pasta do jogo em %s (Vita ligado por USB no VitaShell?)": "game folder not found in %s (is the Vita connected by USB in VitaShell?)",
"nada para copiar: escolha as musicas antes": "nothing to copy: choose the songs first",
"comparando com o Vita ...": "comparing with the Vita ...",
"  %d arquivos para copiar; espaco: precisa de %.0f MB, livres %.0f MB": "  %d files to copy; space: %.0f MB needed, %.0f MB free",
"nao cabe no cartao do Vita: escolha menos musicas": "it does not fit on the Vita's card: choose fewer songs",
"copia incompleta: %s": "incomplete copy: %s",
"    removida do Vita: %s": "    removed from the Vita: %s",
"OK: copiado para %s. As suas opcoes e o save nao foram tocados.": "OK: copied to %s. Your settings and save were not touched.",
"%s nao e uma ISO comum (esta compactada?)": "%s is not a plain ISO (is it compressed?)",
"faltou responder: %s": "no answer given to: %s",
"  nao achei esse arquivo: %s": "  file not found: %s",
"  ISO do EMPRESS: ja conferida": "  EMPRESS ISO: already checked",
"%s nao e o disco 1 do beatmania IIDX 16 EMPRESS + PREMIUM BEST, versao 1.02 (SLPM-55221)": "%s is not disc 1 of beatmania IIDX 16 EMPRESS + PREMIUM BEST, version 1.02 (SLPM-55221)",
"a ISO do EMPRESS difere da copia conhecida: gere-a de novo a partir do disco": "the EMPRESS ISO differs from the known copy: make it again from the disc",
"%s nao foi reconhecida. Precisa ser uma copia exata do disco original de um destes: %s": "%s was not recognized. It must be an exact copy of the original disc of one of these: %s",
"\n%s (%d musicas)": "\n%s (%d songs)",
"todas": "all",
"%s nao parece o cartao do Vita (falta a pasta data). O VitaShell esta no modo USB?": "%s does not look like the Vita's card (no data folder). Is VitaShell in USB mode?",
"nao cabe no cartao do Vita: precisa de %.0f MB, livres %.0f MB. Escolha menos musicas": "it does not fit on the Vita's card: %.0f MB needed, %.0f MB free. Choose fewer songs",
"  copiando %d arquivos (%.0f MB) para %s ...": "  copying %d files (%.0f MB) to %s ...",
"OK: no Vita. Os saves e as opcoes nao foram tocados. Espere a luz do Vita parar antes de tirar o cabo.": "OK: on the Vita. Saves and settings were not touched. Wait for the Vita's light to stop before unplugging the cable.",
"\n[2/4] base do MEGAMIX": "\n[2/4] MEGAMIX base",
"o construtor do MEGAMIX parou: %s": "the MEGAMIX builder stopped: %s",
"\n[3/4] musicas": "\n[3/4] songs",
"  %s: %d musicas (%.0f MB)": "  %s: %d song(s) (%.0f MB)",
"nao consegui ler as musicas do %s: %s\n    Se fala em SHA256, a ISO nao e uma copia exata do disco original.": "could not read the songs of %s: %s\n    If it mentions SHA256, the ISO is not an exact copy of the original disc.",
"  aviso: %s nao entra na lista: o MEGAMIX considera que o EMPRESS ja tem essas partituras": "  note: %s is not added to the list: MEGAMIX considers that EMPRESS already has these charts",
"nenhuma das musicas escolhidas entra na lista": "none of the chosen songs can be added to the list",
"\n[4/4] lista do jogo e arquivos para o Vita": "\n[4/4] game list and files for the Vita",
"nenhuma musica convertida": "no song converted",
"este programa precisa do Python 3.11 ou mais novo (aqui: %d.%d): https://www.python.org/downloads/": "this program needs Python 3.11 or newer (this is %d.%d): https://www.python.org/downloads/",
"Converte musicas dos seus outros discos de beatmania IIDX (PS2) para o port do IIDX 16 no Vita. Sem nenhuma opcao, ele pergunta tudo.": "Converts songs from your other beatmania IIDX (PS2) discs for the Vita port of IIDX 16. With no options, it asks for everything.",
"a ISO do disco 1 do IIDX 16 EMPRESS + PREMIUM BEST": "the ISO of disc 1 of IIDX 16 EMPRESS + PREMIUM BEST",
"a ISO do disco de onde vem as musicas": "the ISO of the disc that the songs come from",
"numeros (ou nomes) das musicas, ou: todas. Somam-se as escolhidas antes": "numbers (or names) of the songs, or: all. They are added to the ones chosen before",
"\nManter tambem as ja escolhidas desse disco? (S/n) ": "\nKeep the songs already chosen from this disc too? (Y/n) ",
"nao": "no",
"so mostra as musicas desse disco": "only show the songs of this disc",
"copia o resultado para o Vita ligado por USB": "copy the result to the Vita connected by USB",
"esquece as musicas escolhidas antes, de todos os discos": "forget the songs chosen before, of every disc",
"pasta de trabalho, com uns 5 GB livres (padrao: uma pasta iidx16musicas no disco onde esta este programa)": "working folder, with about 5 GB free (default: a folder iidx16songs on the drive that this program is on)",
"A conversao precisa de uns 5 GB livres no PC, e em %s so ha %.1f GB. Livres em cada disco:": "The conversion needs about 5 GB free on the PC, and %s has only %.1f GB. Free on each drive:",
"Em que disco ou pasta trabalhar? Escreva a letra ou o caminho, por exemplo E:\n> ": "Which drive or folder to work in? Type the letter or the path, for example E:\n> ",
"  nao achei essa pasta: %s": "  folder not found: %s",
"nada para copiar: converta as musicas antes": "nothing to copy: convert the songs first",
"Conversor de musicas do beatmania IIDX 16 para o Vita - pasta de trabalho: %s\n": "beatmania IIDX 16 song converter for the Vita - working folder: %s\n",
"[1/4] discos": "[1/4] discs",
"ISO nao encontrada: %s": "ISO not found: %s",
"diga onde esta a ISO do EMPRESS:  --empress \"C:/caminho/EMPRESS.iso\"": "say where the EMPRESS ISO is:  --empress \"C:/path/EMPRESS.iso\"",
"Arraste para ca a ISO do EMPRESS (disco 1) e aperte Enter:\n> ": "Drag the EMPRESS ISO (disc 1) here and press Enter:\n> ",
"sem a ISO do EMPRESS nao da para continuar": "cannot go on without the EMPRESS ISO",
"  ja escolhidas do %s: %s": "  already chosen from %s: %s",
"\nArraste a ISO do disco com as musicas novas e aperte Enter%s:\n> ": "\nDrag the ISO of the disc with the new songs here and press Enter%s:\n> ",
" (so Enter: continuar com as escolhidas)": " (Enter alone: go on with the chosen ones)",
"\nNumeros das musicas, separados por espaco (ou: todas):\n> ": "\nSong numbers, separated by spaces (or: all):\n> ",
"  nao entendi: %s": "  not understood: %s",
"(vazio)": "(empty)",
"s": "y", "sim": "yes",
"\nMais algum disco? (s/N) ": "\nAnother disc? (y/N) ",
"diga a ISO do disco e as musicas:  --disco \"D:/PREMIUM BEST.iso\" --musicas 86 94     (--lista ISO mostra os numeros)": "give the disc's ISO and the songs:  --disc \"D:/PREMIUM BEST.iso\" --songs 86 94     (--list ISO shows the numbers)",
"\n  %d musicas, %.0f MB no Vita; espaco em %s: precisa de %.1f GB, livres %.1f GB": "\n  %d song(s), %.0f MB on the Vita; space in %s: %.1f GB needed, %.1f GB free",
"falta espaco em %s: escolha menos musicas, ou use --pasta para trabalhar em outro disco (por exemplo --pasta E:/iidx16musicas)": "not enough space in %s: choose fewer songs, or use --folder to work on another drive (for example --folder E:/iidx16songs)",
"\nOK: %d %s em %s (%.0f MB)": "\nOK: %d %s in %s (%.0f MB)",
"musica pronta": "song ready", "musicas prontas": "songs ready",
"\nPara copiar agora, ligue o Vita no USB (VitaShell) e escreva a letra dele, por exemplo G:\n(so Enter: copiar depois)\n> ": "\nTo copy now, connect the Vita by USB (VitaShell) and type its drive letter, for example G:\n(Enter alone: copy later)\n> ",
"  %s nao parece o cartao do Vita (falta a pasta data). O VitaShell esta no modo USB?": "  %s does not look like the Vita's card (no data folder). Is VitaShell in USB mode?",
"Copie a pasta musicas para ux0:data/BM16/ no Vita, ou rode este programa com  --vita G:": "Copy the musicas folder to ux0:data/BM16/ on the Vita (keep its name), or run this program with  --vita G:",
"Para voltar a ter so as musicas do EMPRESS, apague a pasta ux0:data/BM16/musicas.": "To go back to the EMPRESS songs only, delete the folder ux0:data/BM16/musicas.",
"A pasta %s (4,3 GB) so serve para converter mais musicas depois: pode apagar.": "The folder %s (4.3 GB) is only needed to convert more songs later: you may delete it.",
"\ninterrompido: rode de novo, ele continua de onde da": "\ninterrupted: run it again, it goes on from what is done",
"ERRO: nao consegui baixar da internet (%s). Confira a conexao e rode de novo": "ERROR: could not download from the internet (%s). Check the connection and run this again",
"\nEnter para fechar ": "\nPress Enter to close ",
"ERRO: ": "ERROR: ",
"PASTA": "FOLDER",
}
OPT = {"--disco": ("--disc", "disco"), "--musicas": ("--songs", "musicas"), "--lista": ("--list", "lista"), "--recomecar": ("--restart", "recomecar"), "--pasta": ("--folder", "pasta")}
DOC = '''song_converter.py - songs from your other beatmania IIDX (PS2) discs in the Vita port of IIDX 16.

  python3 song_converter.py                                    asks for everything, step by step
  python3 song_converter.py --list "D:/PREMIUM BEST.iso"       only shows the songs of the disc
  python3 song_converter.py --empress "D:/EMPRESS.iso" --disc "D:/PREMIUM BEST.iso" --songs 86 94 --vita G:

It only needs Python 3.11 or newer, and the internet the first time. The ISOs are read on your PC and never changed; they must be
exact copies of your discs. The result, the "musicas" folder (keep that name), is made from your discs: it is for you only.
'''
# texts that are the same in both: file names, formats, data. Anything else with a space must be in EN
SAME = {'PREMIUM BEST', 'DJ TROOPERS', 'HAPPY SKY', 'IIDX RED', 'beatmania USA', '%d %s', '  %-8s %.1f GB', '%5d  %-34s %5.0f MB', 'ps2rc-musicas 1 %d\n', 'f %d %s\n',
        '# MEGAMIX file -> original disc file (offset, bytes), read by the PS2RC HLE\n', "\\\\([ ()&'\\[\\]+,;!])"}


def english(s):
    t = ast.parse(s)
    lines = s.encode().split(b'\n')
    at = [0]
    for l in lines:
        at.append(at[-1] + len(l) + 1)
    docs = {id(n.body[0].value) for n in ast.walk(t) if isinstance(n, (ast.FunctionDef, ast.ClassDef)) and ast.get_docstring(n)}
    answers = {id(c) for n in ast.walk(t) if isinstance(n, ast.Compare) for o in n.comparators for c in ast.walk(o)}
    spec = lambda x: re.findall(r'%(?:\(\w+\))?[-.\d]*[a-zA-Z%]', x)
    edits, used = [], set()
    for n in ast.walk(t):
        if not (isinstance(n, ast.Constant) and isinstance(n.value, str)) or id(n) in docs or len(n.value) > 3000:
            continue
        v = n.value
        if n is t.body[0].value:
            new = '"""' + DOC + '"""'
        elif v in OPT:
            new = '"%s", dest="%s"' % OPT[v]
        elif v in ('s', 'sim', 'todas') and id(n) not in answers:
            continue
        elif v in EN:
            assert spec(v) == spec(EN[v]), (v, EN[v])
            used.add(v)
            new = repr(EN[v])
        elif v == 'iidx16musicas' and at[n.lineno - 1] == s.encode().index(b'\nWORK = ') + 1:
            new = '"iidx16songs"'
        elif ' ' in v.strip() and v not in SAME and v != 'CDEFGHIJKLMNOPQRSTUVWXYZAB' and not re.fullmatch(r'\d+\w\w style', v):
            raise SystemExit('sem traducao: linha %d %r' % (n.lineno, v))
        else:
            continue
        edits.append((at[n.lineno - 1] + n.col_offset, at[n.end_lineno - 1] + n.end_col_offset, new))
    b = s.encode()
    for lo, hi, new in sorted(edits, reverse=True):
        b = b[:lo] + new.encode() + b[hi:]
    out = b.decode()
    assert used == set(EN), 'texts that are gone: %r' % (set(EN) - used)
    return out
