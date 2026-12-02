/*  Build groups of the Wii U port's additions to the software renderer and the SCU.

    Each group is one compile-time switch. Off (the default of every platform but the Wii U) the code of the
    group is compiled out and the core behaves as upstream. A switch name used in the sources (vidsoft_scroll_fast
    and so on) is then a constant, so the compiler drops the path that is not taken.

      VIDSOFT_FAST    scroll and sprite line loops, VDP1 line loops, compositor fast paths, layer buffer clear
      VIDSOFT_ASYNC   written-page snapshots for the render threads, composite in the background (one frame of
                      latency), every layer on its thread, VDP1 on two threads, frame and VDP1 draw reuse
      SCU_IDLE_SKIP   whole turns of the SCU DSP's idle loop are skipped
      SH2_PPC         the block-timed SH-2 core with the PowerPC recompiler (sh2_ppc/), selected at run time
                      like any SH-2 core

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#ifndef PORTGROUPS_H
#define PORTGROUPS_H

#ifndef VIDSOFT_FAST
#define VIDSOFT_FAST 0
#endif
#ifndef VIDSOFT_ASYNC
#define VIDSOFT_ASYNC 0
#endif
#ifndef SCU_IDLE_SKIP
#define SCU_IDLE_SKIP 0
#endif

/* name, value with its group on (off: 0), what the values mean */
#define PORT_SWITCHES(X) \
   X(vidsoft_scroll_fast, VIDSOFT_FAST ? 4 : 0)  /* 1 cheaper pixel loop, 2 line loop, 3 runs, 4 cell runs with a pixel table */ \
   X(vidsoft_sprite_fast, VIDSOFT_FAST ? 1 : 0)  /* sprite layer values through a table */ \
   X(vidsoft_vdp1_fast,   VIDSOFT_FAST ? 2 : 0)  /* 1 inlined VDP1 line loop, 2 with the written rows tracked */ \
   X(titan_fast,          VIDSOFT_FAST ? 2 : 0)  /* 1 compositor looks at drawn layers only, 2 per-line work hoisted */ \
   X(titan_back_cache,    VIDSOFT_FAST ? 1 : 0)  /* back screen lines filled only when their colour changes */ \
   X(titan_t1_clear,      VIDSOFT_FAST ? 7 : 0)  /* layer buffer clear, bits: 1 dcbz, 2 skip clean, 4 on the drawing thread */ \
   X(vidsoft_t2_copy,     VIDSOFT_ASYNC ? 1 : 0) /* 1 snapshots copy written pages only, 2 and verify */ \
   X(vidsoft_t3_async,    VIDSOFT_ASYNC ? 2 : 0) /* 1 composite on a helper thread, 2 handed over one frame later */ \
   X(vidsoft_t4_layers,   VIDSOFT_ASYNC ? 1 : 0) /* every layer on its thread */ \
   X(vidsoft_reuse,       VIDSOFT_ASYNC ? 1 : 0) /* 1 unchanged layers and frames are not drawn again, 2 draw and compare */ \
   X(vidsoft_vdp1_split,  VIDSOFT_ASYNC ? 1 : 0) /* 1 VDP1 on two threads by rows, 2 and checked against one thread */ \
   X(vidsoft_vdp1_reuse,  VIDSOFT_ASYNC ? 1 : 0) /* 1 a VDP1 draw that repeats the last one is copied, 2 draw and compare */ \
   X(scu_idle_skip,       SCU_IDLE_SKIP ? 1 : 0)

#define PORT_SWITCH_CONST(name, value) enum { name = (value) };
PORT_SWITCHES(PORT_SWITCH_CONST)
#undef PORT_SWITCH_CONST
/* in the source file that owns the switch: marks the place, the switch is a constant */
#define PORT_SWITCH_DEF(name) struct port_switch_##name##_is_constant

#endif
