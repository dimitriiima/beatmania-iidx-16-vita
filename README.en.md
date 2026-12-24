# Beatmania IIDX 16 Vita

**[Português](README.md)**

A native, unofficial, port of the PlayStation 2 version of *beatmania IIDX 16 EMPRESS + PREMIUM BEST*
(SLPM-55221, disc 1.02) to the **PS Vita**, with support for the
[EMPRESS MEGAMIX](https://github.com/marysiamzawka/empress-megamix) mod.

The game's code is translated to C on your own computer, from **your own disc**, and built together with a layer that
stands in for the PS2 hardware.

> **This repository contains nothing from the game**: no files, no translated code, no ready-made VPK. You need your
> own copy, from a disc you own. Please do not ask for or post game files here.

## Status

Tested on a real PS Vita, with MEGAMIX.

| Part | Status |
|---|---|
| Menus, music select and songs at 60 fps | works |
| Sound and music | works |
| Background movies (240x240 and 480x480) | works |
| Animated menu backgrounds (VU1) | works |
| MOD MENU, options that stay saved | works |
| Quick Retry (FREE mode) | works |
| Loading in the background | works; screen changes hardly stop any more (isolated hitches under 0.1 s) |
| Saving scores with MEGAMIX | works; in FREE mode also after each song (with the game's AUTOSAVE on; under 2 s, with a smooth screen) |
| Shorter audio delay (MEGAMIX and the port) | works |
| Songs from other discs (MEGAMIX) | works, without building another VPK ([how to](#songs-from-your-other-discs)); tested with PREMIUM BEST, the other discs not yet |
| VPK with the mod's files inside: the Vita needs only it and the ISO | works |
| Building from scratch with this repository alone | works: `instalar.py` (see below) |

## Controls on the Vita

| Buttons | Action |
|---|---|
| START + SELECT in the menus | the port's menu (screen, filter, rear panel, FPS, MOD MENU) |
| START + SELECT held during a song | leave the song |
| ... then let go of SELECT only (FREE mode) | retry with a new RANDOM |
| ... then let go of START only (FREE mode) | retry with the same arrangement |
| CONTINUE with SELECT held, on the result (FREE mode) | retry with the same arrangement |

### Scores that do not show up

Some MOD MENU options keep the game from recording a score; they are shown in pink. REGUL SPEED is one of them: the
song plays normally, but the record is not saved.

### Settings in `ps2rc.cfg`

| Line | Effect |
|---|---|
| `mmx_save_each_song=0` | save only when a mode is left, as in the original game |
| `bm_fastsave=0` | use the original (slower) code to build and check the save |
| `mmx_keep_options=0` | do not keep the options between modes and sessions |
| `snd_sync=0` | does not hold the music to the frames (default: held, so it stays in time with the keys) |
| `snd_delay_ms=25` | sound buffer during a song, 15 to 50 ms; raise it if the sound breaks up |

## Building

`instalar.py` does everything, from your disc to the VPK (its messages are in Portuguese). It has been
tested from start to finish with the files of this repository alone, on a Windows PC that already had MSYS2 and the VitaSDK;
not yet on a freshly installed one.

**You need:**
- the ISO of **your own** disc 1 of *beatmania IIDX 16 EMPRESS + PREMIUM BEST* (SLPM-55221, version 1.02);
- about 6 GB free on the PC (less than 1 GB stays in use) and 5 GB on the Vita's card, in exFAT;
- a PS Vita with HENkaku/Enso, VitaShell and `libshacccg.suprx`;
- on Windows, [MSYS2](https://www.msys2.org), the **CLANG64** terminal, with
  `pacman -S git make mingw-w64-clang-x86_64-python`;
- [VitaSDK](https://vitasdk.org), with `vdpm taihen`. The installer downloads the tested version of vitaGL for this
  project alone; the one in the VitaSDK stays as it is.

**Steps:**

```
git clone https://github.com/dimitriiima/beatmania-iidx-16-vita
cd beatmania-iidx-16-vita
python3 instalar.py --conferir
python3 instalar.py --iso "C:/path/EMPRESS.iso"
```

The first run only checks the tools. The second does the rest and ends with `=== PRONTO`. If something stops, run the
same command again: it goes on from there. Then connect the Vita over USB with VitaShell and copy the data and the ISO (use your
card's letter instead of `G:`):

```
python3 instalar.py --vita G:
```

This copies the only two things the Vita needs: the VPK (the files prepared from your ISO are inside it) and the ISO. Then
install `ux0:data/BM16/iidx16vita.vpk` with VitaShell. The Vita reads the game straight from the ISO in `ux0:data/BM16/` (any
name ending in `.iso`, not compressed); saves, settings and the session log are kept there too. The extracted files in
`ux0:data/BM16/disc/` work too, and `disc_iso=0` in `ps2rc.cfg` uses only them; `vpk_data=0` takes the MEGAMIX files from the
data folder instead of the VPK.

Everything stays in `C:/iidx16vita` (change it with `--pasta`). **Do not publish anything from that folder**: it is made
from your disc. For your own home screen pictures, put a `sce_sys` folder in it.

## Songs from your other discs

The game takes songs from your other *beatmania IIDX* PS2 discs without compiling anything: the converter reads the ISO, you
choose the songs, and it makes a folder called `musicas` that goes to `ux0:data/BM16/` on the Vita. Keep that name.

**You need:** a VPK built with this version (older ones ignore the folder), Python 3.11 or newer, about 5 GB free on the PC, the
EMPRESS ISO and the other disc's ISO, both exact copies. One file is enough: [`song_converter.py`](song_converter.py).

```
python song_converter.py
```

It asks for everything: the EMPRESS ISO, the disc's ISO, the song numbers and the drive letter of the Vita connected by USB
(VitaShell). In one line:

```
python song_converter.py --empress "C:/path/EMPRESS.iso" --disc "C:/path/PREMIUM BEST.iso" --songs 86 94 --vita G:
```

- **Add songs:** run it again and type only the new numbers. The ones chosen before stay, those of other discs too.
- **Remove songs:** answer `n` when it asks whether to keep the ones already chosen, and type those that stay (or use `--restart`).
- **Back to normal:** delete `ux0:data/BM16/musicas`. Saves are not touched.
- **Where it works:** in the folder `iidx16songs`, on the drive that the converter is on (change it with `--folder`). Do not delete
  it: it holds your choices. Only `megamix/base` (4.3 GB) may be deleted; it is made again when needed.

It recognizes 3rd to 10th style, IIDX RED, HAPPY SKY, DistorteD, GOLD, DJ TROOPERS, PREMIUM BEST and beatmania USA. If the folder
is incomplete or from another version, the game says so and starts with the EMPRESS songs only; `songs_folder=0` in `ps2rc.cfg`
does the same. **Converted songs are made from your discs: do not publish them or pass them on.**

## What is here

| Folder | Contents |
|---|---|
| `patches/` | changes to PS2RC v0.2.1: Vita target, background reads, cache, translator fixes |
| `packs/SLPM-55221_v1.02/` | support for the original game: drawing (GS → vitaGL), sound, fixes |
| `packs/SLPM-55221_MEGAMIX/` | support for the mod: movies, VU1, sounds, options, quick retry |
| `instalar.py` | from the disc to the VPK |
| `tools/megamix/` | the MEGAMIX runtime the port expects (MIT code, already built; [why](tools/megamix/LEIAME.md), in Portuguese) |
| `converter_musicas.py`, `song_converter.py` | the song converter, in Portuguese and in English |
| `tools/musicas/` | the parts of the converter; `montar.py` makes the two files above |
| `tools/check_no_game_data.py` | refuses files made from the game; runs on every push |

## Credits

Based on PS2RC by SandstoneDev
https://github.com/SandstoneDev/PS2RC
Community: https://discord.gg/wV8x46ZTDu

- **EMPRESS MEGAMIX** by marysiamzawka and contributors (MIT).
- **vitaGL** and **vitaShaRK** by Rinnegatamante; **VitaSDK**.
- **libmpeg2** (GPL v2), from komh's version.
- Port code written with the help of Claude, by Anthropic.

## Licence

Code that comes from PS2RC, and the changes to it, is under the [PS2RC License](LICENSE): source-available, **always
free of charge**, with credit and without game data. Third-party components keep their own licences: see
[NOTICE.md](NOTICE.md) and [THIRD_PARTY.md](THIRD_PARTY.md).

A fan project, not affiliated with or endorsed by KONAMI, Sony Interactive Entertainment, SandstoneDev or the MEGAMIX
authors. *beatmania* and *BEMANI* are trademarks of KONAMI; all other trademarks belong to their owners.
