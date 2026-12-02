/*  Page tracking for the software renderer's snapshots, see vidsoft_track.h.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#include <string.h>
#include "vidsoft_track.h"

// Set by every write to VDP1 / VDP2 RAM (one flag per 4 KB) and colour RAM, cleared by the video core when it
// takes its snapshot for the render threads.
u8 Vdp1RamDirty[0x80];
u8 Vdp1ReadPage[0x80];
u8 Vdp2RamDirty[0x80];
u8 Vdp2ColorRamDirty = 1;

void Vdp1RamDirtyAll(void) {
   memset(Vdp1RamDirty, 1, sizeof(Vdp1RamDirty));
}

void Vdp2RamDirtyAll(void) {
   memset(Vdp2RamDirty, 1, sizeof(Vdp2RamDirty));
   Vdp2ColorRamDirty = 1;
}
