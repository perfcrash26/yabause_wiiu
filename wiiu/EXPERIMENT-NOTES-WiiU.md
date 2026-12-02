# Yabause Wii U: experiment notes

By build, the latest first. Speed per game: [BENCHES-WiiU.md](BENCHES-WiiU.md); known issues:
[KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md); how it works: [DESIGN-WiiU.md](DESIGN-WiiU.md).

## 0.9.15-Exp1

The first and final experimental build of Yabause for the Wii U, on the Yabause libretro core at commit `8926b0c`
(Yabause 0.9.15). The Saturn work continues on a different base; see
[What comes next](../README-WiiU.md#what-comes-next).

**Speed on the console** (100% = full speed):

| Game | Where | Speed |
|---|---|---|
| Marvel Super Heroes vs. Street Fighter | menus and attract screens | 98-100% |
| Marvel Super Heroes vs. Street Fighter | a fight, one player against the computer | 65-67% |
| NiGHTS into Dreams | the early part of the first level | 92-100% |
| NiGHTS into Dreams | the heaviest stretch played | 46% |

The first console run of the same game code, before any of the work below, gave NiGHTS 16%.

**Emulation**

- **SH-2 recompiler** for the Saturn's two main CPUs: SH-2 blocks translated to PowerPC code, with a block cache,
  guest registers in host registers and chained blocks. The interpreter stays as the fallback.
- **Multi-threaded software renderer:** VDP1 drawing split over two threads, the scroll layers and the compositor
  on their own threads, compositing in the background (one frame of latency), and frames whose inputs did not
  change are not drawn again.
- **Fast paths** for the scroll layer, sprite layer, VDP1 and compositor line loops.
- **Big-endian fixes** to the Yabause core: bitmap colours, compositor bit positions, the sound DSP instruction
  word, the sound register mirror, save state fields, render thread hand-off and restart, loading a second game.
- **Two faults of the Yabause core fixed**, found by comparing with Kronos and YabaSanshiro. Both made Marvel
  Super Heroes vs. Street Fighter unplayable on every platform, not only the Wii U:
  - the sound chip ignored the envelope hold bit, so the music was near silent;
  - the SCU DSP read every other word in one transfer mode, which scrambled sprites after the title screen and
    gave wrong colours in fights.

**The app**

- Game list for `.cue`, `.chd` and `.iso` images in `sd:/wiiu/yabause/games/` (one level of folders), with a
  help page when the BIOS or the games are missing.
- Per-game RAM cartridge (Auto by product number, none, 1 MB, 4 MB); games not in the list get the 4 MB cartridge.
- Pause menu on HOME: four save state slots, reset, back to the game list, quit.
- GamePad, Pro Controller and Classic Controller; two players.
- The Saturn's backup memory saved while you play, checked when it loads, and restored from the last good copy if
  the Saturn BIOS crashes.
- Sound paced by the console's audio clock; when a game is too slow the pitch dips before the sound breaks up.

**Tested**

- On the console: the launcher, GamePad, pause menu and quitting; Marvel Super Heroes vs. Street Fighter from a
  fresh start through the title, character select and fights, with correct picture and sound; NiGHTS into Dreams
  in play.
- In Cemu only: Pro Controller, Classic Controller, two players, save and load state, Sonic R, Contra: Legacy of
  War, `.chd` and `.iso` images.
- Every change was checked with picture, sound and memory hashes against an x86 build of the same code.

**Not done:** 3D games stay near half speed (the VDP1 needs the GPU, see [DESIGN-WiiU.md](DESIGN-WiiU.md)); save
states without RAM cartridge memory; the BIOS settings screen's crash on Exit.
