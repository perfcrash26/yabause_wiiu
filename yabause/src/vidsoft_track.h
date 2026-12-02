/*  Which pages of VDP1 / VDP2 RAM and whether colour RAM were written since the software renderer last took its
    snapshot for the render threads, and which VDP1 RAM pages a draw read (VIDSOFT_ASYNC, portgroups.h).
    vdp1.c and vdp2.c call these where they store to (or, for a VDP1 draw, read from) that memory; without the
    group they do nothing and V1ReadByte / V1ReadWord are the plain reads.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#ifndef VIDSOFT_TRACK_H
#define VIDSOFT_TRACK_H

#include "portgroups.h"
#include "memory.h"

// one flag per 4 KB page; only the emulation thread touches the dirty flags, the VDP1 threads set read flags
// (same value from both, order irrelevant)
extern u8 Vdp1RamDirty[0x80];
extern u8 Vdp1ReadPage[0x80];
extern u8 Vdp2RamDirty[0x80];
extern u8 Vdp2ColorRamDirty;
void Vdp1RamDirtyAll(void);
void Vdp2RamDirtyAll(void);

#if VIDSOFT_ASYNC || YAB_TEST_SWITCHES
// a store of size bytes at addr (already masked to the 512 KB of the RAM)
static INLINE void Vdp1TrackWrite(u32 addr, u32 size)
{
   Vdp1RamDirty[addr >> 12] = 1;
   if (size > 1)
      Vdp1RamDirty[((addr + size - 1) & 0x7FFFF) >> 12] = 1;
}
static INLINE void Vdp2TrackWrite(u32 addr, u32 size)
{
   Vdp2RamDirty[addr >> 12] = 1;
   if (size > 1)
      Vdp2RamDirty[((addr + size - 1) & 0x7FFFF) >> 12] = 1;
}
static INLINE void Vdp2TrackColorWrite(void) { Vdp2ColorRamDirty = 1; }
#define V1ReadByte(ram, a) (Vdp1ReadPage[((u32)(a) & 0x7FFFF) >> 12] = 1, T1ReadByte(ram, a))
#define V1ReadWord(ram, a) (Vdp1ReadPage[((u32)(a) & 0x7FFFF) >> 12] = 1, Vdp1ReadPage[(((u32)(a) + 1) & 0x7FFFF) >> 12] = 1, T1ReadWord(ram, a))
#else
static INLINE void Vdp1TrackWrite(u32 addr, u32 size) { (void)addr; (void)size; }
static INLINE void Vdp2TrackWrite(u32 addr, u32 size) { (void)addr; (void)size; }
static INLINE void Vdp2TrackColorWrite(void) {}
#define V1ReadByte(ram, a) T1ReadByte(ram, a)
#define V1ReadWord(ram, a) T1ReadWord(ram, a)
#endif

#endif
