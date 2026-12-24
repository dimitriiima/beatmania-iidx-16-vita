# Third-party components

| Where | Component | Licence |
|---|---|---|
| `packs/SLPM-55221_MEGAMIX/src/mpeg2*.c`, `mpeg2*.h`, `vlc.h`, `attributes.h` | [libmpeg2](https://github.com/komh/libmpeg2-os2) 0.5.1, changed for this port | GPL v2 or later (`COPYING.libmpeg2`) |
| `packs/SLPM-55221_MEGAMIX/src/mmx_menu_settings.h`, `mmx_customize_settings.h`, `runtime_syms.txt`; `tools/megamix/runtime/` (built), also inside `converter_musicas.py` and `song_converter.py` | [EMPRESS MEGAMIX](https://github.com/marysiamzawka/empress-megamix) | MIT (below) |
| `packs/SLPM-55221_v1.02/src/iop_rt*.h` | PS2RC | PS2RC License (`LICENSE`) |
| `patches/` (`hle/vita/vita_font.h`) | glyphs of DejaVu Sans Mono | Bitstream Vera / DejaVu licence |
| not included, needed to build | [vitaGL](https://github.com/Rinnegatamante/vitaGL) (LGPL v3), [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK), [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt), [math-neon](https://github.com/andrepuschmann/math-neon), [VitaSDK](https://vitasdk.org) | their own |

This repository distributes source code only, except for `tools/megamix/runtime/` (and its copy in the two song converters): a build of the MEGAMIX code
(see `tools/megamix/LEIAME.md`).

## EMPRESS MEGAMIX

```
MIT License

Copyright (c) 2026 MEGAMIX contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
