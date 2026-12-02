/*  The hooks of the block-timed SH-2 core (SH2_PPC) in the rest of the emulator: a store to work RAM discards
    the blocks made from the written bytes (memory.c), and bulk changes of memory (reset, save-state load) discard
    all of them (yabause.c, memory.c). Without the group both are nothing.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#ifndef SH2_PPC_TRACK_H
#define SH2_PPC_TRACK_H

#if defined(SH2_PPC) && SH2_PPC
#include "sh2blk.h"
/* ram: 0 High Work RAM, 1 Low Work RAM; offset: within the RAM; size 1, 2 or 4 */
#define SH2PPC_WRITE(ram, offset, size) SH2BLK_WRITE_CHECK(ram, offset, size)
static INLINE void SH2PPCFlushAll(void) { SH2BlkFlushAll(); }
#else
#define SH2PPC_WRITE(ram, offset, size) do { } while (0)
static INLINE void SH2PPCFlushAll(void) { }
#endif

#endif
