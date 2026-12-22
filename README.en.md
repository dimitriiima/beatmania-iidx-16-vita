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
| Loading in the background | works; short hitches remain when a screen changes |
| Saving scores with MEGAMIX | works; in FREE mode also after each song (with the game's AUTOSAVE on) |
| Shorter audio delay (MEGAMIX and the port) | works |
| Songs from other discs (MEGAMIX) | works with chosen songs of PREMIUM BEST; the other discs are untested |
| Building from scratch with this repository alone | **not yet** (see below) |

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
| `mmx_keep_options=0` | do not keep the options between modes and sessions |
| `snd_delay_ms=25` | sound buffer during a song, 15 to 50 ms; raise it if the sound breaks up |

## Building

The steps were made one by one on a single machine (Windows, MSYS2 CLANG64) and are being put together into one
installer. For now this repository is for reading, studying and following along. What is here:

| Folder | Contents |
|---|---|
| `patches/` | changes to PS2RC v0.2.1: Vita target, background reads, cache, translator fixes |
| `packs/SLPM-55221_v1.02/` | support for the original game: drawing (GS → vitaGL), sound, fixes |
| `packs/SLPM-55221_MEGAMIX/` | support for the mod: movies, VU1, options, quick retry |
| `vita/` | the script that makes the VPK |
| `tools/musicas/` | code that extracts chosen songs from your other IIDX discs |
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
