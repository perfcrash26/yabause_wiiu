# Yabause Wii U: known issues

By build, the latest first. See [README-WiiU.md](../README-WiiU.md) for installing, controls and settings.

## 0.9.15-Exp1

Speed

- **3D games run at about half speed.** NiGHTS into Dreams: about 46-50% in play on the console. The software renderer and
  the SH-2 emulation share the three cores; there is no GPU rendering.
- **2D fights are not full speed.** Marvel Super Heroes vs. Street Fighter: menus and attract screens at or near
  full speed, a real fight (one player against the computer) at about 66% on the console (39-40 frames per
  second, measured with this build). Earlier figures of
  116% came from a save state whose fighters were not drawn (see below) and do not apply. When a game is too
  slow the sound drops in pitch for a moment before it breaks up.

Faults of the Yabause core (the unmodified core at `8926b0c` behaves the same)

- **Fixed in this build:** two core faults that made Marvel Super Heroes vs. Street Fighter unplayable.
  - Sound: the sound chip ignored the envelope hold bit, so the game's music was near silent.
  - Picture: the SCU DSP read every other word in one transfer mode, which scrambled sprites (title logo after
    Start, character select portraits) and gave wrong colours in fights.
  Both fixes follow what Kronos and YabaSanshiro do, and both were checked on a console: correct picture and
  sound from a fresh start through the title, character select and fights.
- **The Saturn BIOS settings screen crashes on Exit** ("Master SH2 invalid opcode"). A game that asks for a RAM
  cartridge it does not have can drop you into that screen. The app notices the crash, says so on screen, stops
  writing saves and puts the last good backup memory back; go back to the game list.
- **Save states do not contain RAM cartridge memory.** A state of a game that uses the 1 MB or 4 MB cartridge
  loads with whatever the cartridge held at that moment (in Marvel Super Heroes vs. Street Fighter the fighters
  are then missing). Use the game's own saves for such games.

Tested and untested

- **Four games tested:** NiGHTS into Dreams, Marvel Super Heroes vs. Street Fighter, Sonic R, Contra: Legacy of
  War. On the console: the first two (launcher, GamePad, pause menu, quit; MSHvSF from a fresh start into
  fights, NiGHTS in play). Sonic R and Contra were run in an emulator (Cemu) only.
- **Not yet tested on a console:** the Wii U Pro Controller, the Classic Controller, two players, save and load
  state, `.chd` and bare `.iso` images. All pass in Cemu.
- Games on more than one disc, and the 1 MB cartridge games, are untested.

Other

- **HOME opens the app's pause menu**, not the Wii U HOME menu.
- **Software rendering only**, at the Saturn's resolution, with one frame of added latency.
- **No button remapping**, no ROM cartridges (The King of Fighters '95, Ultraman), no Saturn mouse, wheel or
  multitap.
