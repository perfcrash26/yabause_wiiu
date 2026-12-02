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

/*! \file sh2blk.c
    \brief Block execution for the SH-2 interpreter. The rules are in sh2blk.h.
*/

#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "sh2int.h"
#include "sh2blk.h"
#include "sh2ppc.h"
#include "memory.h"
#include "yabause.h"

int sh2_block = 0;
u8 sh2blk_flags[0x10000];
u8 sh2blk_area[0x100];
u8 sh2blk_pages[2][SH2BLK_PAGES + 1];
u32 sh2blk_stats[8];

enum { ST_DECODED, ST_DISCARDED, ST_WRITE_HITS, ST_FLUSHES, ST_MISMATCH, ST_STOPPED, ST_UNCACHED, ST_RUN };

#define BLK_SIZE(n) ((u32)((sizeof(sh2blk) + ((n) - 1) * sizeof(sh2blk_op) + 7) & ~(size_t)7))

#define ARENA_SIZE (8u << 20)
#define ARENA_FIRST 8u               // offset 0 means "no block" in the tables

static const u32 area_mask[4] = { 0, 0xFFFFF, 0xFFFFF, 0x7FFFF };
static u8 *arena;                    // blocks, one after the other
static u32 arena_used;
static u32 *table[4];                // per area: arena offset of the block that starts at byte offset 2*i
static int stopped;                  // blk_stop ran: the block being executed was discarded
static u32 flush_gen;                // counts SH2BlkFlushAll: arena offsets from before are void

//////////////////////////////////////////////////////////////////////////////

static INLINE u8 *area_base(int area)
{
   return area == SH2BLK_AREA_HWRAM ? HighWram : area == SH2BLK_AREA_LWRAM ? LowWram : BiosRom;
}

//////////////////////////////////////////////////////////////////////////////

// Takes the place of every handler of a discarded block. It leaves PC and the cycles alone, so the block
// loop sees "PC is not this instruction + 2" and leaves; SH2BlkExec then finishes the block by fetching.
static void FASTCALL blk_stop(UNUSED SH2_struct *sh)
{
   stopped = 1;
}

//////////////////////////////////////////////////////////////////////////////

static void blk_pages(const sh2blk *b, int add)
{
   u32 p;

   if (b->area > SH2BLK_AREA_LWRAM)
      return;
   for (p = b->start >> SH2BLK_PAGE_SHIFT; p <= (b->end - 1) >> SH2BLK_PAGE_SHIFT; p++)
      sh2blk_pages[b->area - 1][p] += add;
}

//////////////////////////////////////////////////////////////////////////////

static void blk_discard(sh2blk *b)
{
   int i;
   u32 *slot = &table[b->area][b->start >> 1];

   if (b->dead)
      return;
   b->dead = 1;
   for (i = 0; i < b->n; i++)
      b->op[i].fn = blk_stop;
   if (*slot == (u32)((u8 *)b - arena))
      *slot = 0;
   blk_pages(b, -1);
   if (b->code)
      sh2ppc_discarded(b);   // nothing jumps to its code any more
}

//////////////////////////////////////////////////////////////////////////////

void SH2BlkFlushAll(void)
{
   u32 o;

   if (!arena)
   {
      sh2ppc_reset();   // no blocks: nothing of an earlier arena may be found by generated code
      return;
   }
   // a block that is being executed must stop too
   for (o = ARENA_FIRST; o < arena_used; )
   {
      sh2blk *b = (sh2blk *)(arena + o);
      int i;
      for (i = 0; i < b->n; i++)
         b->op[i].fn = blk_stop;
      b->dead = 1;
      if (b->code)
         sh2ppc_flush_block(b);
      o += BLK_SIZE(b->n);
   }
   arena_used = ARENA_FIRST;
   flush_gen++;
   memset(table[SH2BLK_AREA_HWRAM], 0, 0x80000 * sizeof(u32));
   memset(table[SH2BLK_AREA_LWRAM], 0, 0x80000 * sizeof(u32));
   memset(table[SH2BLK_AREA_BIOS], 0, 0x40000 * sizeof(u32));
   memset(sh2blk_pages, 0, sizeof(sh2blk_pages));
   sh2ppc_reset();   // the compiled code of every block goes with it
   sh2blk_stats[ST_FLUSHES]++;
}

//////////////////////////////////////////////////////////////////////////////

void SH2BlkDeInit(void)
{
   int i;

   free(arena);
   arena = NULL;
   arena_used = 0;
   flush_gen++;
   sh2ppc_reset();      // the compiled code and the indirect-branch table go with the blocks
   for (i = 1; i < 4; i++)
   {
      free(table[i]);
      table[i] = NULL;
   }
   memset(sh2blk_pages, 0, sizeof(sh2blk_pages));
}

//////////////////////////////////////////////////////////////////////////////

static int blk_alloc(void)
{
   arena = (u8 *)malloc(ARENA_SIZE);
   table[SH2BLK_AREA_HWRAM] = (u32 *)calloc(0x80000, sizeof(u32));
   table[SH2BLK_AREA_LWRAM] = (u32 *)calloc(0x80000, sizeof(u32));
   table[SH2BLK_AREA_BIOS] = (u32 *)calloc(0x40000, sizeof(u32));
   if (!arena || !table[1] || !table[2] || !table[3])
   {
      SH2BlkDeInit();
      return -1;
   }
   arena_used = ARENA_FIRST;
   return 0;
}

//////////////////////////////////////////////////////////////////////////////

// A store of size bytes at offset of High (ram 0) or Low (ram 1) Work RAM: discard the blocks that hold
// any of those bytes. A block is at most SH2BLK_MAX_BYTES long, so only starts close below can reach.
void FASTCALL SH2BlkInvalidate(int ram, u32 offset, u32 size)
{
   const int area = ram + 1;
   u32 last = offset + size - 1;
   u32 first = offset > SH2BLK_MAX_BYTES - 2 ? (offset - (SH2BLK_MAX_BYTES - 2)) >> 1 : 0;
   u32 s;
   const u32 *t = table[area];

   sh2blk_stats[ST_WRITE_HITS]++;
   if (!t)
      return;
   if (last > 0xFFFFF)
      last = 0xFFFFF;
   for (s = first; s <= last >> 1; s++)
   {
      if (t[s])
      {
         sh2blk *b = (sh2blk *)(arena + t[s]);
         if (b->end > offset)
         {
            blk_discard(b);
            sh2blk_stats[ST_DISCARDED]++;
         }
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

// Decode the block at offset off of an area into ops; returns the number of instructions
static int blk_decode(SH2_struct *sh, int area, u32 off, u32 pc, sh2blk_op *op, u16 *dslot, u32 *end)
{
   const u8 *base = area_base(area);
   int n = 0;
   u8 f;

   do
   {
      u32 insn = T2ReadWord((u8 *)base, off + n * 2);
      op[n].fn = ((opcodefunc *)sh->opcodes)[insn];
      op[n].insn = insn;
      op[n].pc = pc + n * 2;
      f = sh2blk_flags[insn];
      n++;
   } while (!(f & SH2BLK_END) && n < SH2BLK_MAX_INSNS);
   *end = off + n * 2;
   *dslot = 0;
   if (f & SH2BLK_DELAY)
   {
      *dslot = T2ReadWord((u8 *)base, off + n * 2);
      *end += 2;
   }
   return n;
}

//////////////////////////////////////////////////////////////////////////////

static sh2blk *blk_build(SH2_struct *sh, int area, u32 off, u32 pc)
{
   sh2blk_op op[SH2BLK_MAX_INSNS];
   u16 dslot;
   u32 end, size;
   sh2blk *b;
   u32 *slot;
   int n;

   if (!arena && blk_alloc() != 0)
      return NULL;
   n = blk_decode(sh, area, off, pc, op, &dslot, &end);
   size = BLK_SIZE(n);
   if (arena_used + size > ARENA_SIZE)
      SH2BlkFlushAll();
   slot = &table[area][off >> 1];
   if (*slot)   // the same code through another mirror
      blk_discard((sh2blk *)(arena + *slot));
   b = (sh2blk *)(arena + arena_used);
   *slot = arena_used;
   arena_used += size;
   b->pc = pc;
   b->start = off;
   b->end = end;
   b->n = n;
   b->area = area;
   b->dead = 0;
   b->dslot = dslot;
   b->code = NULL;
   b->jn_all = b->jn_native = b->jn_words = 0;
   memset(b->link, 0, sizeof(b->link));
   b->in_head = 0;
   memcpy(b->op, op, n * sizeof(sh2blk_op));
   blk_pages(b, 1);
   sh2blk_stats[ST_DECODED]++;
   return b;
}

//////////////////////////////////////////////////////////////////////////////

static INLINE sh2blk *blk_lookup(SH2_struct *sh, u32 pc)
{
   const int area = sh2blk_area[(pc >> 20) & 0xFF];
   u32 off, o;

   if (area == SH2BLK_AREA_NONE || (pc & 1))
      return NULL;
   off = pc & area_mask[area];
   if (UNLIKELY(off + SH2BLK_MAX_BYTES > area_mask[area] + 1))
      return NULL;
   if (LIKELY(table[area] != NULL) && (o = table[area][off >> 1]) != 0)
   {
      sh2blk *b = (sh2blk *)(arena + o);
      if (LIKELY(b->pc == pc))
         return b;
   }
   return blk_build(sh, area, off, pc);
}

//////////////////////////////////////////////////////////////////////////////

static INLINE u32 blk_fetch(SH2_struct *sh, u32 pc)
{
   if (yabsys.sh2_cache_enabled && (pc & 0xC0000000) == 0xC0000000)
      return DataArrayReadWord(sh, pc);
   return ((fetchfunc *)sh->fetchlist)[(pc >> 20) & 0x0FF](sh, pc);
}

//////////////////////////////////////////////////////////////////////////////

// Mode 1, the reference: run one block (or the rest of one that has run n instructions), one fetch per
// instruction.
static INLINE void blk_run_fetch(SH2_struct *sh, int n)
{
   for (;;)
   {
      const u32 pc = sh->regs.PC;
      const u32 insn = blk_fetch(sh, pc) & 0xFFFF;

      sh->instruction = insn;
      ((opcodefunc *)sh->opcodes)[insn](sh);
      n++;
      if ((sh2blk_flags[insn] & SH2BLK_END) || n >= SH2BLK_MAX_INSNS || sh->regs.PC != pc + 2)
         return;
   }
}

//////////////////////////////////////////////////////////////////////////////

// Mode 3: is the cached block what a decode of memory gives right now?
static void blk_verify(SH2_struct *sh, sh2blk *b)
{
   sh2blk_op op[SH2BLK_MAX_INSNS];
   u16 dslot;
   u32 end;
   int n = blk_decode(sh, b->area, b->start, b->pc, op, &dslot, &end);
   int bad = b->dead || n != b->n || end != b->end || dslot != b->dslot;
   int i;

   for (i = 0; !bad && i < n; i++)
      bad = op[i].fn != b->op[i].fn || op[i].insn != b->op[i].insn || op[i].pc != b->op[i].pc;
   if (bad)
      sh2blk_stats[ST_MISMATCH]++;
}

//////////////////////////////////////////////////////////////////////////////

static void blk_exec_verify(SH2_struct *sh, u32 cycles)
{
   static u32 inject;

   while (sh->cycles < cycles)
   {
      u32 pc = sh->regs.PC;
      sh2blk *b = blk_lookup(sh, pc);
      int i;

      if (!b)
      {
         sh2blk_stats[ST_UNCACHED]++;
         blk_run_fetch(sh, 0);
         continue;
      }
      sh2blk_stats[ST_RUN]++;
      blk_verify(sh, b);
      for (i = 0; i < b->n; i++)
      {
         // each instruction against memory as it is now, unless a store has already discarded the block
         if (b->op[i].fn != blk_stop && (b->op[i].insn != (blk_fetch(sh, pc) & 0xFFFF) || b->op[i].pc != pc))
            sh2blk_stats[ST_MISMATCH]++;
         sh->instruction = b->op[i].insn;
         b->op[i].fn(sh);
         pc += 2;
         // now and then, discard the running block after its first instruction as a store into it would: the
         // rest must run through the stop handler and the fetch loop and still end where mode 1 ends it
         if (i == 0 && b->n > 1 && !b->dead && ++inject % 61 == 0)
            blk_discard(b);
         if (sh->regs.PC != pc)
            break;
      }
      if (stopped)
      {
         stopped = 0;
         sh2blk_stats[ST_STOPPED]++;
         blk_run_fetch(sh, i);
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

static void blk_exec_cached(SH2_struct *sh, u32 cycles)
{
   while (sh->cycles < cycles)
   {
      u32 pc = sh->regs.PC;
      sh2blk *b = blk_lookup(sh, pc);
      const sh2blk_op *op, *end;

      if (UNLIKELY(!b))
      {
         sh2blk_stats[ST_UNCACHED]++;
         blk_run_fetch(sh, 0);
         continue;
      }
      op = b->op;
      end = op + b->n;
      do
      {
         sh->instruction = op->insn;
         op->fn(sh);
         op++;
         pc += 2;
      } while (sh->regs.PC == pc && op < end);
      if (UNLIKELY(stopped))
      {
         // the block was discarded under us; op[-1] was the stop handler, not an instruction
         stopped = 0;
         sh2blk_stats[ST_STOPPED]++;
         blk_run_fetch(sh, (int)(op - b->op) - 1);
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

// For the simulator of sh2ppc_sim.c: where the blocks (and their "dead" bytes) live
u8 *sh2blk_arena_base(u32 *size)
{
   *size = ARENA_SIZE;
   return arena;
}

//////////////////////////////////////////////////////////////////////////////

// Mode 5: compiled blocks call this after their first instruction; now and then it discards the block, as a
// store into it would
void sh2ppc_inject_hook(sh2blk *b)
{
   static u32 inject;

   if (!b->dead && ++inject % 61 == 0)
      blk_discard(b);
}

//////////////////////////////////////////////////////////////////////////////

// a compiled block starts to run (the simulator calls this when sh2ppc_count is set)
void sh2blk_count_run(u32 arena_offset)
{
   const sh2blk *b = (const sh2blk *)(arena + arena_offset);

   sh2ppc_stats[SH2PPC_ST_X_BLOCKS]++;
   sh2ppc_stats[SH2PPC_ST_X_INSNS] += b->jn_all;
   sh2ppc_stats[SH2PPC_ST_X_NATIVE] += b->jn_native;
   sh2ppc_stats[SH2PPC_ST_X_NWORDS] += b->jn_words;
   if (sh2ppc_count & 2)
   {
      int i;
      for (i = 0; i < b->n; i++)
      {
         sh2ppc_hist[sh2ppc_kind[b->op[i].insn]]++;
         sh2ppc_count_regs(b->op[i].insn);
      }
      if (sh2blk_flags[b->op[b->n - 1].insn] & SH2BLK_DELAY)
      {
         sh2ppc_hist[sh2ppc_kind[b->dslot]]++;
         sh2ppc_count_regs(b->dslot);
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

// Modes 4 and 5: the blocks of mode 2 as PowerPC code (sh2ppc.c). Generated code goes from block to block by
// itself, with the budget test of the loop below between any two blocks, and comes back here when cycles >=
// budget or when it needs a block looked up, compiled or finished.
static void blk_exec_jit(SH2_struct *sh, u32 cycles)
{
   u32 link = 0, link_gen = 0;   // the direct branch that led to the block being looked up
   int cache = 0;                // an indirect branch did

   while (sh->cycles < cycles)
   {
      sh2blk *b = blk_lookup(sh, sh->regs.PC);
      u32 r;

      if (UNLIKELY(!b))
      {
         sh2blk_stats[ST_UNCACHED]++;
         blk_run_fetch(sh, 0);
         link = 0;
         cache = 0;
         continue;
      }
      if (UNLIKELY(!b->code))
      {
         const int c = sh2ppc_compile(sh, b);
         if (c == 0)
         {
            // the code cache is full: everything goes, this block is looked up and compiled again
            SH2BlkFlushAll();
            continue;
         }
         if (c < 0)
         {
            // cannot be compiled: by its handlers, as mode 2
            const sh2blk_op *op = b->op, *end = op + b->n;
            u32 pc = sh->regs.PC;

            sh2ppc_stats[SH2PPC_ST_FALLBACK]++;
            do
            {
               sh->instruction = op->insn;
               op->fn(sh);
               op++;
               pc += 2;
            } while (sh->regs.PC == pc && op < end);
            if (UNLIKELY(stopped))
            {
               stopped = 0;
               sh2blk_stats[ST_STOPPED]++;
               blk_run_fetch(sh, (int)(op - b->op) - 1);
            }
            link = 0;
            cache = 0;
            continue;
         }
      }
      if (link && link_gen == flush_gen)
         sh2ppc_link(link, b);
      if (cache)
         sh2ppc_cache_target(b);
      link_gen = flush_gen;
      r = sh2ppc_run(sh, b->code, cycles);
      link = 0;
      cache = 0;
      if (r & SH2PPC_RET_LINK)
      {
         if (link_gen == flush_gen)
            link = r & ~SH2PPC_RET_LINK;
      }
      else if (r == SH2PPC_RET_LOOKUP)
         cache = 1;
      else if (UNLIKELY(r))
      {
         // a block was discarded while it ran and stopped after r instructions
         sh2blk_stats[ST_STOPPED]++;
         sh2ppc_stats[SH2PPC_ST_STOPPED]++;
         blk_run_fetch(sh, (int)r);
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

void FASTCALL SH2BlkExec(SH2_struct *context, u32 cycles)
{
   if (sh2_block == 1 || yabsys.sh2_cache_enabled)
   {
      // with the SH-2 cache emulation on, fetches and stores go through the cache lines: nothing is cached
      if (arena_used > ARENA_FIRST)
         SH2BlkFlushAll();
      while (context->cycles < cycles)
         blk_run_fetch(context, 0);
   }
   else if (sh2_block == 3)
      blk_exec_verify(context, cycles);
   else if (sh2_block >= 4 && sh2ppc_ready())
      blk_exec_jit(context, cycles);
   else
      blk_exec_cached(context, cycles);
}
