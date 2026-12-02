# Yabause Wii U

A native Wii U build of **Yabause**, the Sega Saturn emulator RetroArch core, with usability shims.

This quick first pass runs Marvel Super Heroes vs. Street Fighter (MSHvSF) fights at 66% and NiGHTS into Dreams at about 50%.  No further changes coming.  Yabause has too many core bugs and is defunct. Kronos is better maintained with more fixes and features.  See plans below.

NOTICE DO NOT REMOVE:  There are NO plans to ship a "release". It is primarily a test bed for driving performance, stability and usability enhancements to a whole suite of WiiU emulators, and a frozen point before the Saturn work moves to a different core.

This project only exists because of the work of the Yabause team and everyone before them, including the
libretro maintainers of the Yabause core, the nullDC PowerPC emitters, the wut toolchain and so much more.

**Version Yabause 0.9.15-Exp1** (experimental build; based on Yabause 0.9.15, the libretro core at commit
`8926b0c`)

This is the final experimental build of Yabause for the Wii U.

See: AI / Claude Disclosure below

## Status as of 0.9.15-Exp1

- **Target:** full speed for 2D games, and a measured base for the 3D ones.

### Done

- 2D games: menus and attract screens run at or near full speed; a fight in Marvel Super Heroes vs. Street
  Fighter runs at about 66% on the console (39-40 frames per second, measured with this build in a real fight,
  one player against the computer).
- Marvel Super Heroes vs. Street Fighter plays with correct picture and sound. Two faults of the Yabause core
  were fixed for this: the sound chip ignored the envelope hold bit (music near silent), and the SCU DSP read
  every other word in one transfer mode (scrambled sprites and wrong colours after the title screen).
- 3D games run at about half speed: NiGHTS into Dreams at about 46-50% in play.
- A PowerPC recompiler for the SH-2s (block cache, guest registers in host registers, blocks chained in generated
  code), with the interpreter as a fallback.
- The software renderer on four threads: VDP1 drawing on two, the scroll layers on their own threads, and the
  compositor in the background, with frames and layers that did not change not drawn again.
- Big-endian fixes across the emulator (bitmap colours, compositor, sound registers, save states).
- A player app: game list, per-game RAM cartridge setting, pause menu, four save state slots, two players,
  GamePad, Wii U Pro Controller and Classic Controller.
- Benches: speed on the console for every build, from the first run (16%) to this one, in
  [BENCHES-WiiU.md](wiiu/BENCHES-WiiU.md).

### Known issues

Stated plainly; details in [KNOWN-ISSUES-WiiU.md](wiiu/KNOWN-ISSUES-WiiU.md).

- **3D games are slow:** about half speed (NiGHTS into Dreams about 46-50% in play).
- **2D fights are not full speed:** Marvel Super Heroes vs. Street Fighter fights run at about 66%; the sound
  has short gaps while a game runs below full speed.
- **The Saturn BIOS settings screen crashes on Exit** (invalid opcode), also a fault of the core.
- **Save states do not contain RAM cartridge memory**, so they are not reliable for games that use a cartridge.
- **Four games tested:** NiGHTS into Dreams, Marvel Super Heroes vs. Street Fighter, Sonic R and Contra: Legacy
  of War. Anything else is untested.
- **Pro Controller, Classic Controller, two players and save states** were verified in an emulator (Cemu) only,
  not on a console. The same goes for Sonic R and Contra.
- Software rendering only, at the Saturn's resolution; one frame of added latency.

## What comes next

This is the final experimental build of Yabause for the Wii U. The experiment taught us what we needed to
know: a PowerPC recompiler for the SH-2s and work spread over the three cores carry the CPU side on the Wii U;
2D games run at or near full speed outside the heaviest fights; 3D games need the GPU, which a software
renderer cannot replace (NiGHTS into Dreams stays near half speed); and Yabause itself is no longer maintained
(the two Marvel Super Heroes vs. Street Fighter fixes came from comparing it with its successors).

The next experiment is planned on a different base:

- **Kronos** as the emulation core: the most recent and most accurate descendant of Yabause, with wider game
  support, including the ST-V arcade board.
- **The PowerPC recompiler and the Wii U layer from this build** (threads, presentation, audio, controllers,
  and the test tools), carried over.
- **A new GX2 renderer** modelled on YabaSanshiro's OpenGL ES renderer, since Kronos's own renderer needs
  compute shaders that the Wii U's GPU does not have.

All three come from the same family and share Yabause's licence (GPL version 2 or later). No further work is
planned on this Yabause build.

## Installing

You need:

- a Wii U with the **Aroma** homebrew environment (<https://aroma.foryour.cafe>; a setup guide is at
  <https://wiiu.hacks.guide>), which shows `.wuhb` apps on the Wii U Menu;
- an SD card formatted FAT32, the one Aroma runs from;
- a **Sega Saturn BIOS** file and **your own Saturn games**. **The BIOS and the games are not part of this
  project and are never bundled**; you have to supply your own.

Steps:

1. Download `yabause.wuhb` from the Exp1 entry on this repository's Releases page and copy it to
   `sd:/wiiu/apps/yabause/`.
2. Put the BIOS in `sd:/wiiu/yabause/system/`, named exactly `saturn_bios.bin`, `sega_101.bin` or
   `mpr-17933.bin`.
3. Put your games in `sd:/wiiu/yabause/games/`, as one of:
   - a `.cue` with its track files next to it. The track files must be raw binary (`.bin`, or `.iso` for the data
     track); a `.cue` that names compressed audio tracks (`.mp3`, `.ogg`) does not play its music;
   - a `.chd`;
   - a bare `.iso` (data only, no CD audio).

   A folder per game is fine (one level).
4. Put the card in the Wii U, launch **Yabause Exp1** from the Wii U Menu and pick a game.

Games that need a RAM cartridge (for example Marvel Super Heroes vs. Street Fighter) get it automatically; see
[SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md).

The app creates its folders at the first start; if the BIOS or the games are missing it shows a page that says
what goes where.

Files under `sd:/wiiu/yabause/`:

| Path | Contents |
|---|---|
| `games/` | your games |
| `system/` | the Saturn BIOS |
| `saves/` | the Saturn's backup memory, one file per game (`<game>.srm`) |
| `states/` | save states (`<game>.state1` to `.state4`) |
| `settings.txt` | settings for all games |
| `gamecfg/<game>.txt` | settings of one game |

## Controls

The same on the GamePad, the Wii U Pro Controller and the Classic Controller (Pro).

| Saturn pad | Wii U |
|---|---|
| D-pad | D-pad or left stick |
| A B C | Y B A (the bottom arc, as on the Saturn pad) |
| X Y Z | L X R |
| L / R | ZL / ZR |
| Start | + |
| Pause menu | HOME |
| Save state / load state (slot 1) | hold − and press L / R |
| Quit to the Wii U Menu | hold − and + for a second |

Two players: by default the GamePad and the first Pro or Classic Controller are both player 1 and the second
controller is player 2. The Controls page of the launcher can make the GamePad player 1 alone and the first
controller player 2.

## Settings

- **Cartridge** (per game, in the launcher): Auto, None, 1 MB RAM cartridge, 4 MB RAM cartridge. Auto picks the
  cartridge for the games known to need one and gives every other game the 4 MB cartridge.
- **Who is player 1** (Controls page), see above.
- **State slot** 1 to 4 (pause menu).

There are no speed settings: the recompiler, the render threads and frame reuse are always on. All settings,
the pause menu and the development keys of `config.txt`: [SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md).

## Features

- **PowerPC recompiler** for the two SH-2 processors
- **Software renderer on four threads**, picture on the TV and the GamePad through GX2
- **Audio** through the console's audio hardware, with the emulation paced by the sound clock
- **GamePad, Pro Controller, Classic Controller**; two players
- **Save states** (four slots) and the Saturn's backup memory saved while you play
- **RAM cartridges** (1 MB and 4 MB) chosen per game
- `.cue`, `.chd` and `.iso` disc images

## Building for Wii U

See [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md).

## Credits

- **Yabause** — Guillaume Duhamel, Theo Berkau, Anders Montonen and the Yabause team (see `yabause/AUTHORS`).
- **The libretro core of Yabause** and **libretro-common** — the libretro team.
- **PowerPC emitters** — from nullDC4Wii / nulldc_wiiu (BenoitAdam94 and the nullDC authors), MIT licence; the
  SH-2 recompiler emits its code with them.
- **RAM cartridge game list** — from the game database of Kronos (the Kronos team), GPL-2.0-or-later.
- **libchdr** and its bundled zlib, LZMA and FLAC — CHD disc images.
- **Roboto** font — Google, SIL Open Font Licence.
- **wut** (Wii U toolchain & library) — the devkitPro / wut team.
- **Wii U build & optimizations** — perfcrash26, with Claude (see below).

Licences and notices for all of these: [THIRD-PARTY-NOTICES.md](wiiu/THIRD-PARTY-NOTICES.md). Yabause and this
build are under the GNU General Public License, version 2 or later (`yabause/COPYING`).

## More

- [EXPERIMENT-NOTES-WiiU.md](wiiu/EXPERIMENT-NOTES-WiiU.md): what is in each build
- [KNOWN-ISSUES-WiiU.md](wiiu/KNOWN-ISSUES-WiiU.md): known issues, by build
- [BENCHES-WiiU.md](wiiu/BENCHES-WiiU.md): speed on the console, by build, from the first run to this build
- [DESIGN-WiiU.md](wiiu/DESIGN-WiiU.md): how it's fast, the limits found, and what's next
- [SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md): every setting, the pause menu and `config.txt`
- [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md): building from source
- [THIRD-PARTY-NOTICES.md](wiiu/THIRD-PARTY-NOTICES.md): third-party code and its licences

## AI / Claude Disclosure

This Wii U build — the SH-2 PowerPC recompiler, the threaded renderer work, the big-endian fixes, the GX2
presentation, the AX audio, the player app, and the build and test tooling — was developed by perfcrash26 working
with **Claude (Anthropic's AI coding assistant, via Claude Code)**. Claude wrote and edited the code, ran the
build-and-test cycles, and analyzed the profiling data; every change was directed and reviewed, and tested in an
emulator and on real hardware ([KNOWN-ISSUES-WiiU.md](wiiu/KNOWN-ISSUES-WiiU.md) lists what is not yet tested on a
console). The Yabause emulator is the work of its developers (see Credits).
