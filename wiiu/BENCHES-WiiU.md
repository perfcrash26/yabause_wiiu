# Yabause Wii U: benches

Speed measured on a Wii U, by build, from the first console run to this build. 100% = Saturn speed (60 frames
per second); a game at full speed shows about 100%.

- Known problems per game: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md)

## How it was measured

- **Console only.** Every figure below was measured on a Wii U. The Cemu emulator was used to check that the
  console gives the same picture and sound (hashes) as the reference, never as a speed gauge: its timing on a
  shared PC varied by about 30% between runs.
- **Two kinds of run.**
  - *Bench*: a test build of the same code (not part of this repository) that runs a game for a fixed number of
    frames from a save state or a cold boot, with no picture and no sound unless noted ("blind"), and reports the
    mean time per frame. Three such builds, 900 frames per run: **test build 1** (the first console run),
    **test build 2** (render work moved off the emulation core) and **test build 3** (SH-2 recompiler and the
    renderer's fast paths).
  - *Player*: this app, with picture and sound, played by hand. It reports frames per second and the emulator's
    work per frame over every 600 frames.
- **Logs** went over UDP from the console to a PC during the run.
- **Per-component times** come from a sampling profiler in the bench build (1 kHz program-counter samples on each
  core), converted to milliseconds per frame.

## NiGHTS into Dreams (3D)

| Build | Date | What was measured | Speed | ms per frame |
|---|---|---|---|---|
| test build 1 (first console run) | 2026-11-30 | bench, gameplay save state, 4 render threads | 16.3% | 102.3 |
| test build 1 | 2026-11-30 | the same, 1 render thread | 9.8% | 170.4 |
| test build 2 | 2026-11-30 | bench, gameplay save state, render work off the emulation core | 23.4% | 71.1 |
| test build 3 | 2026-11-30 | bench, gameplay save state, recompiler, render fast paths | 49.7% | 33.5 |
| test build 3 | 2026-11-30 | the same with picture and sound | 48.3% | 34.5 |
| this build | 2026-12-02 | player, real play: early part of the first level | 92-100% (55-60 fps) | 10.9-16.4 work |
| this build | 2026-12-02 | player, real play: the heaviest stretch played | 46% (27.7 fps) | 36.0 work |

## Marvel Super Heroes vs. Street Fighter (2D, 4 MB RAM cartridge)

| Build | Date | What was measured | Speed | ms per frame |
|---|---|---|---|---|
| test build 1 (first console run) | 2026-11-30 | bench, demo-fight save state \* | 16.2% \* | 102.6 |
| test build 2 | 2026-11-30 | bench, demo-fight save state \* | 35.8% \* | 46.5 |
| test build 3 | 2026-11-30 | bench, demo-fight save state, blind \* | 115.9% \* | 14.4 |
| test build 3 | 2026-11-30 | the same with picture and sound \* | 104.5% \* | 16.0 |
| player, before the two core fixes | 2026-12-01 | player, real fight (wrong colours, no sound) | 63-71% (38-42 fps) | 23.5-26.2 work |
| this build | 2026-12-02 | player, menus and attract screens | 98-100% (59-60 fps) | 8.9-12.3 work |
| this build | 2026-12-02 | player, real fight, one player against the computer | 65-67% (39-40 fps) | 24.7-25.4 work |

\* **Not comparable to a real fight.** These runs started from a save state of the attract-demo fight. The
emulator's save states do not contain the RAM cartridge's memory, which is where this game keeps the fighters'
graphics, so the fighters were not drawn in these runs. Measured off the console with a state that does include
the cartridge memory, a real fight costs about 1.85 to 2.1 times the work of the demo-fight state. The rows are
kept to show the progress of the emulation core and the renderer, not as the speed of the game.

## Per component, before and after

Test build 1 (first console run) against test build 3, NiGHTS gameplay, per frame. The emulation core is core 1; the render
threads run on cores 0 and 2.

| Component | Test build 1 | Test build 3 |
|---|---|---|
| SH-2 emulation (both CPUs) | about 20 ms, interpreter on core 1 | 3.1 ms of recompiled code (plus about 2.5 ms of support in C) on core 1 |
| Layer buffer clears | 18 ms on core 1 | 0.4 ms on the render cores |
| Snapshot copies for the render threads | 15 ms on core 1 | 3.0 ms (copies and compares) on core 1 |
| Drawing and compositing left on core 1 | 18 ms | none |
| Scroll layers | 41 ms (single-thread profile) | 12.7 ms over cores 0 and 2 |
| VDP1 polygon lines | 31 ms (single-thread profile) | 29.4 ms line loop + 5.4 ms set-up over cores 0 and 2 |
| Compositor | 21 ms (single-thread profile) | 9.2 ms over cores 0 and 2 |

Marvel Super Heroes vs. Street Fighter, same builds (demo-fight state): the SH-2 went from about 17 ms (interpreter)
to 1.7 ms of recompiled code, and the SCU from 9.5 ms to about 0.4 ms on core 1.

What is left in NiGHTS is VDP1: about 35 ms of work per frame on the two render cores, against the 33 ms they
have at full speed. That is why 3D games stay near half speed with a software renderer.

## Sources

- Test builds 1, 2 and 3: measured on 2026-11-30 on a Wii U, from the builds' logs and sampling profiles. They were
  development builds made before the history in this repository was put in order, so they have no commit here.
- Player before the two core fixes: measured on 2026-12-01 on a Wii U, from the player's log.
- This build: measured on 2026-12-02 on a Wii U with a build of the same emulation code as this one (it differs
  only in documents and in a code clean-up that leaves the picture and sound unchanged, checked by hashes).
- Real fight against demo-fight state (1.85-2.1 times): measured on 2026-12-02 off the console, by instruction
  counts on x86 and frame times in Cemu, from a new real-fight state that includes the cartridge memory.
