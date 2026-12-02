# Yabause Wii U: third-party code and licences

Yabause and this build are free software under the GNU General Public License, version 2 or (at your option) any
later version: `yabause/COPYING`. The built app contains or links the parts below. `wiiu/make-notices.sh` collects
their licence texts into `THIRD-PARTY-NOTICES.txt`, which is bundled inside `yabause.wuhb` and placed beside it
(the build fails if a text is missing).

| Part | Where | Origin | Licence |
|---|---|---|---|
| Yabause | `yabause/` | the Yabause team, <https://yabause.org>; this tree is the libretro core, <https://github.com/libretro/yabause> at commit `8926b0c` | GPL-2.0-or-later, `yabause/COPYING` |
| libretro API and libretro-common | `yabause/src/libretro/` | the libretro team | MIT (notice at the top of each file) |
| Musashi 68000 core | `yabause/src/musashi/` | Karl Stenerud | MIT-style permission notice at the top of `yabause/src/musashi/m68k.h` |
| C68K 68000 core (in the source tree, not built: the build uses Musashi) | `yabause/src/c68k/` | Stéphane Dallongeville | GPL-2.0-or-later (notice in the files) |
| libchdr | `yabause/src/libchdr/` | Romain Tisserand and contributors (code from MAME, Aaron Giles) | BSD-3-Clause, `yabause/src/libchdr/LICENSE.txt` |
| LZMA SDK 19.00 | `yabause/src/libchdr/deps/lzma-19.00/` | Igor Pavlov | public domain, `LICENSE` there |
| FLAC 1.3.3 (libFLAC) | `yabause/src/libchdr/deps/flac-1.3.3/` | Xiph.Org Foundation, Josh Coalson | BSD-3-Clause, `COPYING.Xiph` there |
| zlib 1.2.11 | `yabause/src/libchdr/deps/zlib-1.2.11/` | Jean-loup Gailly, Mark Adler | zlib licence (in `zlib.h`) |
| PowerPC emitters | `yabause/src/sh2_ppc/ppcemit/` | nullDC4Wii / nulldc_wiiu (`emitter/PPCEmit`), BenoitAdam94 and the nullDC authors | MIT, `yabause/src/sh2_ppc/ppcemit/LICENSE.nulldc` |
| RAM cartridge game list | `wiiu/player/cart_db.c` | the game database of Kronos (`yabause/src/utils/src/db.c`), the Kronos team, <https://github.com/FCare/Kronos> | GPL-2.0-or-later |
| Roboto font (bitmap rendering) | `wiiu/player/ui/font_roboto.h` | Google | SIL Open Font License 1.1, `wiiu/licenses/Roboto-OFL.txt` |
| Player structure, raw SD reads | `wiiu/player/`, `wiiu/common/fsraw_wiiu.c` | our pcsx_rearmed Wii U build (same authors) | GPL-2.0-or-later |
| Yabause logo (menu art) | `wiiu/art/yabause-logo.png` | the Yabause team (`yabause/src/cocoa/Yabause.icns`) | as Yabause |
| wut | linked library | the wut team, <https://github.com/devkitPro/wut> | zlib licence, `wiiu/licenses/wut-LICENSE.txt` |
| devkitPPC runtime (newlib, libgcc) | linked library | devkitPro, Red Hat and contributors, the GNU project | newlib's BSD-style licences; GPL-3.0-or-later with the GCC Runtime Library Exception |

No Sega code or data is included: the Saturn BIOS and the games are supplied by the user.

## nullDC PowerPC emitters (MIT)

The full text is in `yabause/src/sh2_ppc/ppcemit/LICENSE.nulldc`.

## Roboto (SIL Open Font License 1.1)

The full text is in `wiiu/licenses/Roboto-OFL.txt`.
