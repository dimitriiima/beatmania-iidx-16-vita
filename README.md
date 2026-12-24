# Beatmania IIDX 16 Vita

**[English](README.en.md)**

Port nativo, não oficial da versão de PlayStation 2 de *beatmania IIDX 16 EMPRESS + PREMIUM BEST*
(SLPM-55221, disco 1.02) para o **PS Vita**, com suporte ao mod
[EMPRESS MEGAMIX](https://github.com/marysiamzawka/empress-megamix).

O código do jogo é traduzido para C no seu computador, a partir do **seu próprio disco**, e compilado junto com uma
camada que faz o papel do hardware do PS2.
> **Este repositório não contém nada do jogo**: nem arquivos, nem código traduzido, nem VPK pronto. Você precisa de
> uma cópia sua, do disco que você possui. Por favor, não peça nem publique arquivos do jogo aqui.

## Estado atual

Testado em um PS Vita real, com o MEGAMIX.

| Parte | Estado |
|---|---|
| Menus, seleção de música e partidas a 60 fps | funciona |
| Som e músicas | funciona |
| Vídeos de fundo (240x240 e 480x480) | funciona |
| Fundos animados dos menus (VU1) | funciona |
| MOD MENU e opções que continuam salvas | funciona |
| Quick Retry (modo FREE) | funciona |
| Carregamento em segundo plano | funciona; as trocas de tela quase não param mais (engasgos isolados de menos de 0,1 s) |
| Salvar pontuações com o MEGAMIX | funciona; no modo FREE, também depois de cada música (com o AUTOSAVE do jogo ligado; leva menos de 2 s, com a tela fluida) |
| Áudio com atraso reduzido (MEGAMIX e port) | funciona |
| Músicas de outros discos (MEGAMIX) | funciona, sem gerar outro VPK ([como fazer](#músicas-dos-seus-outros-discos)); testado com o PREMIUM BEST, os outros discos ainda não |
| VPK com os arquivos do mod dentro: no Vita, só ele e a ISO | funciona |
| Compilar do zero só com este repositório | funciona: `instalar.py` (veja abaixo) |

## Controles no Vita

| Botões | Ação |
|---|---|
| START + SELECT nos menus | menu do port (tela, filtro, painel traseiro, FPS, MOD MENU) |
| START + SELECT segurados durante a música | sair da música |
| ... e soltar só o SELECT (modo FREE) | recomeçar com outro RANDOM |
| ... e soltar só o START (modo FREE) | recomeçar com a mesma ordem das notas |
| CONTINUE com SELECT segurado, no resultado (modo FREE) | recomeçar com a mesma ordem das notas |

### Pontuações que não aparecem

Algumas opções do MOD MENU impedem o jogo de registrar a pontuação; elas aparecem em rosa. O REGUL SPEED é uma delas:
com ele ligado, a música é jogada normalmente, mas o recorde não é salvo.

### Ajustes no `ps2rc.cfg`

| Linha | Efeito |
|---|---|
| `mmx_save_each_song=0` | salva só ao sair do modo, como no jogo original |
| `bm_fastsave=0` | usa o código original (mais lento) para montar e conferir o salvamento |
| `mmx_keep_options=0` | não guarda as opções entre os modos e sessões |
| `snd_sync=0` | não prende a música aos quadros (padrão: presa, para não sair do ritmo das teclas) |
| `snd_delay_ms=25` | reserva de som durante a música, de 15 a 50 ms; aumente se o som falhar |

## Como compilar

`instalar.py` faz tudo, do seu disco até o VPK. Já foi testado do começo ao fim, só com
os arquivos deste repositório, em um PC com Windows que já tinha o MSYS2 e o VitaSDK. Em um PC recém-instalado, ainda não.

**Você precisa de:**
- a ISO do **seu** disco 1 de *beatmania IIDX 16 EMPRESS + PREMIUM BEST* (SLPM-55221, versão 1.02);
- uns 6 GB livres no PC (depois sobra menos de 1 GB usado) e 5 GB no cartão do Vita, em exFAT;
- um PS Vita com HENkaku/Enso, VitaShell e `libshacccg.suprx`;
- no Windows, o [MSYS2](https://www.msys2.org), terminal **CLANG64**, com
  `pacman -S git make mingw-w64-clang-x86_64-python`;
- o [VitaSDK](https://vitasdk.org), com `vdpm taihen`. O instalador baixa a vitaGL na versão testada, só para este
  projeto; a do VitaSDK não muda.

**Passos:**

```
git clone https://github.com/dimitriiima/beatmania-iidx-16-vita
cd beatmania-iidx-16-vita
python3 instalar.py --conferir
python3 instalar.py --iso "C:/caminho/EMPRESS.iso"
```

O primeiro comando do instalador só confere as ferramentas. O segundo faz o resto e termina com `=== PRONTO`. Se algo
parar, rode o mesmo comando de novo: ele continua de onde parou. Da ISO saem os arquivos do MEGAMIX e o código traduzido, e
tudo isso vai **dentro do VPK**. Para o Vita vão só duas coisas: o VPK e a ISO. Com o Vita no USB pelo VitaShell, este
comando copia as duas (troque `G:` pela letra do cartão):

```
python3 instalar.py --vita G:
```

Depois, no VitaShell, instale `ux0:data/BM16/iidx16vita.vpk`. O Vita lê o jogo direto da ISO, que fica em `ux0:data/BM16/`
(qualquer nome terminado em `.iso`, sem compactação). Nessa pasta o jogo também guarda os saves, as configurações e o
registro da sessão. Os arquivos extraídos em `ux0:data/BM16/disc/` também servem, e só eles são usados com `disc_iso=0` no
`ps2rc.cfg`; com `vpk_data=0` os arquivos do MEGAMIX vêm da pasta de dados, e não do VPK.

Tudo fica em `C:/iidx16vita` (mude com `--pasta`). **Não publique nada dessa pasta, nem o VPK**: tudo é feito do seu disco. Para usar
ícones seus na tela inicial, coloque uma pasta `sce_sys` nela.

## Músicas dos seus outros discos

O jogo aceita músicas dos seus outros discos de *beatmania IIDX* de PS2 sem compilar nada: o conversor lê a ISO, você escolhe
as músicas e ele cria a pasta `musicas`, que vai para `ux0:data/BM16/` no Vita.

**Você precisa de:** o VPK feito com esta versão (os anteriores não leem a pasta), Python 3.11 ou mais novo, uns 5 GB livres
no PC, a ISO do EMPRESS e a do outro disco, em cópias exatas. Basta um arquivo:
[`converter_musicas.py`](converter_musicas.py) (em inglês, [`song_converter.py`](song_converter.py)).

```
python3 converter_musicas.py
```

Ele pergunta tudo: a ISO do EMPRESS, a ISO do disco, os números das músicas e a letra do Vita ligado no USB (VitaShell). Em
uma linha só:

```
python3 converter_musicas.py --empress "C:/caminho/EMPRESS.iso" --disco "C:/caminho/PREMIUM BEST.iso" --musicas 86 94 --vita G:
```

- **Somar músicas:** rode de novo e digite só os números novos. As escolhidas antes continuam, também as de outros discos.
- **Tirar músicas:** responda `n` quando ele perguntar se mantém as já escolhidas e digite as que ficam (ou use `--recomecar`).
- **Voltar ao normal:** apague a pasta `ux0:data/BM16/musicas`. Os saves não são tocados.
- **Onde ele trabalha:** na pasta `iidx16musicas`, no disco onde o conversor está (mude com `--pasta`). Não a apague: ela guarda
  as suas escolhas. Só `megamix/base` (4,3 GB) pode ser apagada; ela é refeita quando precisar.

São reconhecidos: 3rd a 10th style, IIDX RED, HAPPY SKY, DistorteD, GOLD, DJ TROOPERS, PREMIUM BEST e beatmania USA. Se a pasta
estiver incompleta ou for de outra versão, o jogo avisa e abre só com as músicas do EMPRESS; `songs_folder=0` no `ps2rc.cfg`
faz o mesmo. **As músicas convertidas são feitas dos seus discos: não as publique nem as passe adiante.**

## O que há no repositório

| Pasta | Conteúdo |
|---|---|
| `patches/` | mudanças no PS2RC v0.2.1: alvo do Vita, leituras em segundo plano, cache, correções do tradutor |
| `packs/SLPM-55221_v1.02/` | suporte ao jogo original: desenho (GS → vitaGL), som, correções |
| `packs/SLPM-55221_MEGAMIX/` | suporte ao mod: vídeos, VU1, sons, opções, quick retry |
| `instalar.py` | do disco até o VPK |
| `tools/megamix/` | o runtime do MEGAMIX que o port espera (código MIT, já compilado; [por quê](tools/megamix/LEIAME.md)) |
| `converter_musicas.py`, `song_converter.py` | o conversor de músicas, em português e em inglês |
| `tools/musicas/` | as partes do conversor; `montar.py` gera os dois arquivos acima |
| `tools/check_no_game_data.py` | recusa arquivos feitos a partir do jogo; roda a cada envio |

## Créditos

Based on PS2RC by SandstoneDev
https://github.com/SandstoneDev/PS2RC
Community: https://discord.gg/wV8x46ZTDu

- **EMPRESS MEGAMIX**, de marysiamzawka e colaboradores (MIT).
- **vitaGL** e **vitaShaRK**, de Rinnegatamante; **VitaSDK**.
- **libmpeg2** (GPL v2), pela versão de komh.
- Código do port escrito com a ajuda do Claude, da Anthropic.

## Licença

O código que vem do PS2RC, e as mudanças nele, seguem a [licença do PS2RC](LICENSE): código disponível, **sempre
gratuito**, com crédito e sem dados de jogos. Os componentes de terceiros mantêm as próprias licenças: veja
[NOTICE.md](NOTICE.md) e [THIRD_PARTY.md](THIRD_PARTY.md).

Projeto de fãs, sem relação com a KONAMI, a Sony Interactive Entertainment, a SandstoneDev ou os autores do MEGAMIX, e
sem o aval deles. *beatmania* e *BEMANI* são marcas da KONAMI; as demais marcas são de seus donos.
