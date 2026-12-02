# Yabause Wii U: building

You need Docker. From the repo root:

```
docker build -t yabause-wiiu wiiu
docker run --rm -v "$PWD":/src yabause-wiiu wiiu/build-wiiu.sh
```

`wiiu/Dockerfile` is devkitPro's devkitPPC image, pinned to the version this build was made with (devkitPPC r51
with GCC 16.2, wut and `wuhbtool`), plus Python with Pillow for the menu art. `wiiu/build-wiiu.sh`:

1. builds the **Yabause libretro core** as a static library for the Wii U
   (`make -C yabause/src/libretro platform=wiiu STRICT_FP=1`);
2. builds the **player** (`wiiu/player`) against it: `yabause.rpx`;
3. draws the Wii U Menu icon and splash images from the Yabause logo (`wiiu/art/make_art.py`);
4. collects the licence texts with `wiiu/make-notices.sh` (`COPYING.txt` and `THIRD-PARTY-NOTICES.txt`; it fails
   if a text is missing; the texts that are not elsewhere in the tree are in `wiiu/licenses/`);
5. packs `wiiu/dist/yabause.wuhb` with `wuhbtool`, with the licence texts inside it, copies them beside it and
   writes `SHA256SUMS`.

Objects are built in `wiiu/build/`, outside the source folders. Install the `.wuhb` as described in
[Installing](../README-WiiU.md#installing). No BIOS or game is part of the build.

Build options:

| Option | Effect |
|---|---|
| `platform=wiiu` | the Wii U block of the libretro Makefile (devkitPPC, wut, big-endian, static library) |
| `STRICT_FP=1` | no fast maths: the picture is the same bit for bit as on an x86 build with `FASTMATH=0` |
| `PORT_GROUPS=0` | the Wii U build's additions compiled out (`yabause/src/portgroups.h`): the core behaves as upstream |
| `VERSION="..."` (player) | the version line shown in the launcher |

Source layout:

- `wiiu/player/`: the app (launcher, pause menu, settings, save states, pacing); `wiiu/player/ui/`: text and panels.
- `wiiu/common/`: the platform layer: GX2 presentation thread, AX audio and its play rate rule, raw SD reads for
  disc images, controllers, the log, code memory for the recompiler.
- `wiiu/art/`: the menu art.
- `yabause/src/sh2_ppc/`: the block-timed SH-2 core: block cache, PowerPC code generator, a simulator that runs
  the generated code on other hosts, and the emitters (`ppcemit/`).
- `yabause/src/vidsoft_*_fast.h`, `vidsoft_vdp1_reuse.h`, `vidsoft_track.*`: the renderer's line loops and page
  tracking; the threading, snapshots and frame reuse are in `vidsoft.c` and `titan/titan.c`.
- `yabause/src/thr-wiiu.c`: threads; `yabause/src/portgroups.h`: the build groups.

`wiiu/player/pace_test.c` is a test of the sound pacing rule for the build host
(`gcc -O2 -I../common pace_test.c -o pace_test && ./pace_test`).
