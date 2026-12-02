# Yabause Wii U: how it's fast, and what's next

Speed per build: [BENCHES-WiiU.md](BENCHES-WiiU.md). Source layout: [BUILDING-WiiU.md](BUILDING-WiiU.md).

## Where the work runs

The Wii U has three PowerPC 750 cores at 1.24 GHz. This build splits the Saturn over them:

| Core | Work |
|---|---|
| 1 | the emulation: both SH-2s (recompiled), the 68000 sound CPU, the sound chip, the SCU, the CD block; recompiled code may only run on this core |
| 0 | a render thread (scroll layers, VDP1 lines, compositing) and the GX2 present thread |
| 2 | the other render threads |

Sound goes out through AX, the console's audio hardware, and the emulation is paced by it: when the sound queue
is full the emulation waits, so a game that is fast enough runs at exactly the Saturn's rate, and a game that is
too slow builds no lag.

## Optimizations

What took NiGHTS into Dreams from 16% to about 50% on the console, largest first (figures per frame, from the
profiles in [BENCHES-WiiU.md](BENCHES-WiiU.md#per-component-before-and-after)):

- **SH-2 recompiler.** A block-timed SH-2 core with a block cache, and a code generator that turns each SH-2 block
  into PowerPC code: guest registers held in host registers, blocks chained to each other in generated code, short
  paths for memory accesses. The SH-2s went from about 20 ms (interpreter) to 3.1 ms. The interpreter
  stays as the fallback, and the generated code is also checked by a simulator on the build host.
- **Render work off the emulation core.** Layer buffer clears, drawing and compositing ran on core 1 in the first
  build (about 36 ms). They now run on the render cores, and the emulation core only takes a snapshot of the video
  memory each frame, copying only the pages the game wrote (15 ms to 3 ms).
- **Compositing in the background.** The compositor finishes a frame while the emulation runs the next one; this
  adds one frame of latency.
- **Fast paths for the line loops.** The scroll layers (41 ms to 12.7 ms over two cores), the compositor (21 ms to
  9.2 ms) and the VDP1 lines go through loops specialised for each pixel format and mode, inlined, with table
  look-ups in place of branches.
- **Frames that did not change are not drawn again.** If a frame's inputs (video memory, registers) are the same as
  the last one's, the last picture is shown; VDP1 draw lists repeated from the previous frame are copied. Menus and
  2D games gain the most.
- **SCU DSP idle loop.** Whole turns of the DSP's wait loop are skipped (9.5 ms to 0.4 ms in Marvel Super Heroes vs.
  Street Fighter).
- **Bit-exact by construction.** Every change was checked by picture, sound and memory hashes against an x86 build
  of the same code with strict floating point, in Cemu and on the console. Matching hashes are not the same as a
  correct picture, so games were also looked at past their title screens.

## Limits found

- **VDP1 polygons.** In NiGHTS about 35 ms of the render cores' time per frame goes to drawing the VDP1's
  distorted sprites and polygons, against the 33 ms that full speed allows on two cores. A software renderer cannot
  close this; the GPU has to draw them.
- **Real fights in 2D games.** Marvel Super Heroes vs. Street Fighter runs its fights at about 66%: the fighters
  are large VDP1 sprites from the RAM cartridge, the same limit as above.

## What's next

No further work is planned on this Yabause build. The next experiment moves to a different base (see
[README-WiiU.md](../README-WiiU.md#what-comes-next)):

1. **Kronos** as the emulation core, the most recent and most accurate descendant of Yabause.
2. **The recompiler and the Wii U layer from this build**, carried over.
3. **A GX2 renderer** modelled on YabaSanshiro's OpenGL ES renderer, so that VDP1 polygons are drawn by the GPU.

A lesson from this build for the next one: here the threading, snapshots, frame reuse and fast paths grew inside
Yabause's renderer files (`vidsoft.c`, `titan/titan.c`) and could only partly be moved out later. The next build
keeps each of them in its own files behind a written interface from the start.
