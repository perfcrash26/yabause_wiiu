/*  SH-2 interpreter: block timing mode and pre-decoded block cache.

    This file is part of Yabause.

    Yabause is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    Yabause is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Yabause; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
*/

#ifndef SH2BLK_H
#define SH2BLK_H

#include "sh2core.h"

/* sh2_block (master and slave SH-2 of the plain interpreter core only; the SH-1 and the debug interpreter never use it):
     0  the interpreter as it always was: "cycles < budget" is tested before every instruction
     1  block timing, one fetch per instruction: THE REFERENCE for the block cache and for a later recompiler
     2  block timing from the pre-decoded block cache; must give the same machine state as 1 at every point
     3  2, and every block and every instruction is compared with a fresh fetch before it runs (sh2blk_stats);
        it also discards one running block in 61 after its first instruction, to exercise that path
     4  the blocks of mode 2 compiled to PowerPC code (sh2ppc.h); same machine state as 2 at every block end.
        The code tests the budget between blocks as the loop of mode 2 does and chains to the next block itself.
        Where generated code cannot run (no codegen area, wrong core, not a PowerPC and no simulator) it is 2.
     5  4, and one running block in 61 is discarded after its first instruction (as 3 does)

   BLOCK TIMING RULES (mode 1 defines them, mode 2 reproduces them)

   SH2InterpreterExec(context, budget) is unchanged up to its main loop:
     a. SH2HandleInterrupts, once per call, as before. Interrupts are accepted only there.
     b. The idle pre-pass (SH2idleParse when isIdle, else SH2idleCheck), as before and with its own rules: it
        interprets up to the first conditional branch, SH2idleCheck with the per-instruction budget test it always
        had, and it may raise cycles to the budget (DROP_IDLE). It is a prelude of the slice, not part of a block; it
        fetches every instruction, so the block cache plays no part in it.
     c. Then: while (cycles < budget) run one block. The budget is tested ONLY here. A block that starts runs to
        its end, so a slice overshoots by up to one block; SH2Exec carries the overshoot into the next slice as
        it always did for the last instruction. Callers that ask for "cycles + 1" to step one instruction
        (SH2Step, SH2StepOver: debugger only) get one block instead.

   A block is the run of instructions that starts at the PC where rule c found cycles < budget. After each
   executed instruction (cycle costs are the handlers' own, unchanged) the block ends when any of these holds:
     1. the instruction is a block-end opcode (SH2BLK_END, set by handler in SH2InterpreterInit):
          bf bt bf/s bt/s (taken or not)  bra braf bsr bsrf jmp jsr rts rte  trapa  sleep
          ldc Rm,SR  ldc.l @Rm+,SR        (the interrupt mask may change: the next slice entry must see it early)
          every undecoded opcode          (illegal-instruction exception or HLE BIOS call)
        A delayed branch runs its delay slot inside its handler (SH2delay, a fresh fetch); the slot belongs to
        the block and never starts or ends one by itself.
     2. SH2BLK_MAX_INSNS instructions have run in this block (the delay slot is not counted);
     3. PC is not the instruction's address + 2. This is how a stalled instruction ends a block: mov.l/mov.w
        @Rm,Rn on the CD block (sh2_check_wait) and sleep add their cycles and leave PC alone, so the same
        instruction starts the next block if budget is left, exactly one try per block.
   No other instruction ends a block. Stores to on-chip, SCU, SMPC or VDP registers raise interrupts or start
   the other CPU without the scheduler: mode 0 does not stop for them either (it runs to the budget and takes
   interrupts at the next SH2Exec), so block mode only adds its overshoot of at most one block.

   Rules 1-3 are evaluated on what was just executed, so they do not depend on what memory holds beyond that
   instruction. That is what lets mode 2 switch to fetching in the middle of a block (see below).

   BLOCK CACHE (modes 2 and 3)

   Cached: code in the BIOS ROM, Low Work RAM and High Work RAM as the interpreter's fetch table maps them (any
   mirror), at an even PC, not within SH2BLK_MAX_BYTES of the end of the area. Everything else (cartridge,
   VDP1 RAM, invalid areas, odd PC, the SH-2 cache emulation switched on) runs the mode 1 loop. Blocks are keyed
   by the full PC and shared by both CPUs (same opcode table, handlers take the context).

   A block holds {handler, instruction word, pc} up to and including the first SH2BLK_END opcode or
   SH2BLK_MAX_INSNS entries. It covers the bytes of those instructions plus the delay slot of a final delayed
   branch (the slot is still fetched by SH2delay; it is tracked for the verifier and the recompiler).

   Invalidation: sh2blk_pages[ram][offset >> SH2BLK_PAGE_SHIFT] counts the live blocks that cover a page of
   Low (index 1) or High (index 0) Work RAM. Every store tests it (SH2BLK_WRITE_CHECK in memory.c) and calls
   SH2BlkInvalidate on a non-zero count, which discards exactly the blocks that overlap the written bytes. A
   discarded block has all its handlers replaced by a stop handler: if it is the block being executed it stops
   before its next instruction and the rest of the block runs through the mode 1 loop with the instruction count
   carried over, so a block that rewrites itself still ends where mode 1 ends it. Bulk changes (save-state
   load, reset, init) call SH2BlkFlushAll. */

#define SH2BLK_MAX_INSNS 32
#define SH2BLK_MAX_BYTES (SH2BLK_MAX_INSNS * 2 + 2)	/* with the delay slot */

#define SH2BLK_END   1	/* sh2blk_flags: the block ends after this instruction */
#define SH2BLK_DELAY 2	/* it has a delay slot */

#define SH2BLK_PAGE_SHIFT 8
#define SH2BLK_PAGES (0x100000 >> SH2BLK_PAGE_SHIFT)

/* fetch areas of sh2blk_area[(PC >> 20) & 0xFF]; 1 and 2 index sh2blk_pages as area - 1 */
#define SH2BLK_AREA_NONE  0
#define SH2BLK_AREA_HWRAM 1
#define SH2BLK_AREA_LWRAM 2
#define SH2BLK_AREA_BIOS  3

typedef void (FASTCALL *sh2blk_fn)(SH2_struct *);	/* opcodefunc of sh2int.h */

typedef struct
{
   sh2blk_fn fn;
   u32 insn;
   u32 pc;
} sh2blk_op;

typedef struct
{
   u32 site, orig, next, linked;
} sh2blk_link;

typedef struct
{
   u32 pc;       // PC of the first instruction (the key, with its mirror bits)
   u32 start;    // bytes [start, end) of the area: the instructions and a final delay slot
   u32 end;
   u16 n;        // instructions
   u8 area;
   u8 dead;      // discarded: out of the table, handlers replaced by the stop handler
   u16 dslot;    // delay slot word of the last instruction when it has one
   u16 jn_all;   // recompiler statistics: guest instructions with the delay slot, of those native,
   u16 jn_native;
   u16 jn_words; // host instructions on the straight path of the native ones
   void *code;   // mode 4: entry of the compiled block, NULL until it first runs
   // mode 4: the direct branches out of this block. site: word of the code cache that jumps (0 none), orig: that
   // word while it is not linked, next: the next record that jumps to the same target (arena offset, 0 end)
   sh2blk_link link[2];
   u32 in_head;  // first record that jumps to this block (arena offset, 0 none)
   sh2blk_op op[1];
} sh2blk;

extern int sh2_block;

/* The SH-2 core of this folder, registered like the interpreter and sh2_dynarec/ (SH2Interface_struct). It is the
   interpreter with SH2BlkExec as its Exec for the two SH-2s; the frontend selects it when sh2_block is not 0.
   Defined in sh2int_ppc.h, which sh2int.c includes: it needs the interpreter's handlers and fetch functions. */
#define SH2CORE_PPC 10
extern SH2Interface_struct SH2PPC;
extern u8 sh2blk_flags[0x10000];	/* filled by SH2InterpreterInit (SH-2 model) */
extern u8 sh2blk_area[0x100];		/* filled by SH2InterpreterInit from the fetch table */
extern u8 sh2blk_pages[2][SH2BLK_PAGES + 1];

/* decoded, discarded by a store, store checks that hit, flushes, verify mismatches (mode 3), blocks stopped
   while running, blocks run uncached, blocks run from the cache (counted in mode 3 only) */
extern u32 sh2blk_stats[8];

void FASTCALL SH2BlkExec(SH2_struct *context, u32 cycles);
void FASTCALL SH2BlkInvalidate(int ram, u32 offset, u32 size);
void SH2BlkFlushAll(void);
void SH2BlkDeInit(void);

/* ram: 0 High Work RAM, 1 Low Work RAM; offset: within the RAM; size 1, 2 or 4 */
#define SH2BLK_WRITE_CHECK(ram, offset, size) \
   do { \
      if (UNLIKELY(sh2blk_pages[ram][(offset) >> SH2BLK_PAGE_SHIFT] | \
                   sh2blk_pages[ram][((offset) + (size) - 1) >> SH2BLK_PAGE_SHIFT])) \
         SH2BlkInvalidate(ram, offset, size); \
   } while (0)

#endif
