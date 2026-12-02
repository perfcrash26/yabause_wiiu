/*  SH-2 to PowerPC recompiler: a simulator for the code it generates (development hosts).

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

/*! \file sh2ppc_sim.c
    \brief Runs the PowerPC code of sh2ppc.c where it cannot run for real (an x86 host).

    It knows the instructions sh2ppc.c emits and nothing else: an unknown instruction stops the program, so an
    instruction the code generator was not meant to use is found at once. It decodes the instruction words by
    the PowerPC book, independently of the encoders. Addresses in the simulated code are made-up 32-bit ones;
    a region table says which host memory they stand for and how it is laid out (the emulator's memory arrays
    keep their host byte order, so "big-endian RAM" goes through the T2 accessors).
*/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "sh2int.h"
#include "sh2ppc.h"
#include "memory.h"

#ifdef SH2PPC_SIM

#define MAX_REGIONS 16
#define MAX_FNS 512

static sh2ppc_region regions[MAX_REGIONS];
static int n_regions;
static struct { void *fn; int sig; u64 calls; } fns[MAX_FNS];
static int n_fns;

static u32 R[32], CR, LR, CTR, CA;

// SH2SIM_CALLS=1 in the environment: at exit, how often generated code called each C function, and for the
// memory functions of the context (0-2 read byte/word/long, 3-5 write) the 64 KB areas they were called for
static u64 ctx_calls[6];
static u32 ctx_area[6][0x10000];
static u64 stub_count[SIM_STUBS];   // host instructions executed in each stub
static int report;

static void call_report(void)
{
   int i, j;

   for (i = 0; i < 6; i++)
   {
      fprintf(stderr, "[sh2ppc sim] memory function %d: %llu calls\n", i, (unsigned long long)ctx_calls[i]);
      for (j = 0; j < 0x10000; j++)
         if (ctx_area[i][j] > ctx_calls[i] / 100)
            fprintf(stderr, "[sh2ppc sim]    %04Xxxxx %u\n", j, (unsigned)ctx_area[i][j]);
   }
   for (i = 0; i < SIM_STUBS; i++)
      if (stub_count[i])
         fprintf(stderr, "[sh2ppc sim] stub %d (%s): %llu instructions\n", i, sh2ppc_sim_stub_name[i],
                 (unsigned long long)stub_count[i]);
   for (i = 0; i < n_fns; i++)
      if (fns[i].calls)
         fprintf(stderr, "[sh2ppc sim] function %p: %llu calls\n", fns[i].fn, (unsigned long long)fns[i].calls);
}

/* executed: host instructions in blocks, in the stub area, calls of C functions, runs from C */
u64 sh2ppc_sim_count[4];
u32 sh2ppc_sim_stub_end;
u32 *sh2ppc_sim_entry;
u32 sh2ppc_sim_stub_start[SIM_STUBS];

//////////////////////////////////////////////////////////////////////////////

static void sim_die(const char *what, u32 pc, u32 v)
{
   fprintf(stderr, "[sh2ppc sim] %s (pc %08X, %08X)\n", what, (unsigned)pc, (unsigned)v);
   abort();
}

//////////////////////////////////////////////////////////////////////////////

void sh2ppc_sim_region(u32 base, u32 size, void *host, int kind)
{
   int i;

   for (i = 0; i < n_regions; i++)
      if (regions[i].base == base)
         break;
   if (i == MAX_REGIONS)
      sim_die("too many regions", 0, base);
   if (i == n_regions)
      n_regions++;
   regions[i].base = base;
   regions[i].size = size;
   regions[i].host = host;
   regions[i].kind = kind;
}

//////////////////////////////////////////////////////////////////////////////

u32 sh2ppc_sim_addr(const void *host)
{
   int i;

   for (i = 0; i < n_regions; i++)
   {
      const sh2ppc_region *r = &regions[i];
      if (r->kind != SIMR_VARS && (const u8 *)host >= (const u8 *)r->host && (const u8 *)host < (const u8 *)r->host + r->size)
         return r->base + (u32)((const u8 *)host - (const u8 *)r->host);
   }
   sim_die("host address outside every region", 0, (u32)(uintptr_t)host);
   return 0;
}

//////////////////////////////////////////////////////////////////////////////

u32 sh2ppc_sim_fn(void *fn, int sig)
{
   int i;

   for (i = 0; i < n_fns; i++)
      if (fns[i].fn == fn)
         return SIM_FN_BASE + i * 16;
   if (n_fns == MAX_FNS)
      sim_die("too many functions", 0, 0);
   fns[n_fns].fn = fn;
   fns[n_fns].sig = sig;
   return SIM_FN_BASE + n_fns++ * 16;
}

//////////////////////////////////////////////////////////////////////////////

static const sh2ppc_region *find(u32 ea, u32 pc)
{
   static const sh2ppc_region *last;
   int i;

   if (last && ea - last->base < last->size)
      return last;
   for (i = 0; i < n_regions; i++)
      if (ea - regions[i].base < regions[i].size)
         return last = &regions[i];
   sim_die("access outside every region", pc, ea);
   return NULL;
}

static void *host_of(u32 ea, u32 pc)
{
   const sh2ppc_region *r = find(ea, pc);
   return (u8 *)r->host + (ea - r->base);
}

//////////////////////////////////////////////////////////////////////////////

static const size_t ctx_fn_off[6] = {
   offsetof(SH2_struct, MappedMemoryReadByte), offsetof(SH2_struct, MappedMemoryReadWord),
   offsetof(SH2_struct, MappedMemoryReadLong), offsetof(SH2_struct, MappedMemoryWriteByte),
   offsetof(SH2_struct, MappedMemoryWriteWord), offsetof(SH2_struct, MappedMemoryWriteLong)
};

static u32 load(u32 ea, int size, u32 pc)
{
   const sh2ppc_region *r = find(ea, pc);
   const u32 off = ea - r->base;
   u8 *p = (u8 *)r->host + off;
   int i;

   switch (r->kind)
   {
      case SIMR_CTX:
         if (off - (u32)offsetof(SH2_struct, DataArray) < 0x1000)
         {
            // the data array: bytes in the order of the emulated machine
            u8 *da = ((SH2_struct *)r->host)->DataArray;
            const u32 o = off - (u32)offsetof(SH2_struct, DataArray);
            return size == 4 ? T2ReadLong(da, o) : size == 2 ? T2ReadWord(da, o) : T2ReadByte(da, o);
         }
         if (size == 4)
         {
            // a function pointer of the context: hand out a made-up address that stands for "call it"
            for (i = 0; i < 6; i++)
               if (off == ctx_fn_off[i])
                  return SIM_FNCTX_BASE + i * 16;
            return *(u32 *)p;
         }
         if (size == 2)
            return *(u16 *)p;
         return *p;
      case SIMR_T2:
         if (size == 4)
            return T2ReadLong((u8 *)r->host, off);
         if (size == 2)
            return T2ReadWord((u8 *)r->host, off);
         return T2ReadByte((u8 *)r->host, off);
      case SIMR_BYTES:
         if (size != 1)
            sim_die("wide load from a byte region", pc, ea);
         return *p;
      case SIMR_VARS:
         if (size != 4 || (off & 3))
            sim_die("bad load of a pointer variable", pc, ea);
         return sh2ppc_sim_addr(*((u8 ***)r->host)[off / 4]);
      case SIMR_STACK:
      case SIMR_WORDS:
         if (size != 4 || (off & 3))
            sim_die("narrow load of a word", pc, ea);
         return *(u32 *)p;
   }
   sim_die("load from a region that has no data", pc, ea);
   return 0;
}

static void store(u32 ea, int size, u32 v, u32 pc)
{
   const sh2ppc_region *r = find(ea, pc);
   const u32 off = ea - r->base;
   u8 *p = (u8 *)r->host + off;

   switch (r->kind)
   {
      case SIMR_CTX:
         if (off - (u32)offsetof(SH2_struct, DataArray) < 0x1000)
         {
            u8 *da = ((SH2_struct *)r->host)->DataArray;
            const u32 o = off - (u32)offsetof(SH2_struct, DataArray);
            if (size == 4)
               T2WriteLong(da, o, v);
            else if (size == 2)
               T2WriteWord(da, o, (u16)v);
            else
               T2WriteByte(da, o, (u8)v);
            return;
         }
      /* fall through */
      case SIMR_STACK:
         if (size == 4)
            *(u32 *)p = v;
         else if (size == 2)
            *(u16 *)p = (u16)v;
         else
            *p = (u8)v;
         return;
      case SIMR_T2:
         if (size == 4)
            T2WriteLong((u8 *)r->host, off, v);
         else if (size == 2)
            T2WriteWord((u8 *)r->host, off, (u16)v);
         else
            T2WriteByte((u8 *)r->host, off, (u8)v);
         return;
   }
   sim_die("store to a read-only region", pc, ea);
}

//////////////////////////////////////////////////////////////////////////////

static void host_call(u32 pc)
{
   u32 ret = 0xDEAD0003;
   int i;

   if (pc >= SIM_FNCTX_BASE)
   {
      SH2_struct *sh = (SH2_struct *)host_of(R[3], pc);
      ctx_calls[(pc - SIM_FNCTX_BASE) / 16 % 6]++;
      ctx_area[(pc - SIM_FNCTX_BASE) / 16 % 6][R[4] >> 16]++;
      switch ((pc - SIM_FNCTX_BASE) / 16)
      {
         case 0: ret = sh->MappedMemoryReadByte(sh, R[4]); break;
         case 1: ret = sh->MappedMemoryReadWord(sh, R[4]); break;
         case 2: ret = sh->MappedMemoryReadLong(sh, R[4]); break;
         case 3: sh->MappedMemoryWriteByte(sh, R[4], (u8)R[5]); break;
         case 4: sh->MappedMemoryWriteWord(sh, R[4], (u16)R[5]); break;
         case 5: sh->MappedMemoryWriteLong(sh, R[4], R[5]); break;
         default: sim_die("bad context function", pc, 0);
      }
   }
   else
   {
      const u32 idx = (pc - SIM_FN_BASE) / 16;
      if (idx >= (u32)n_fns || ((pc - SIM_FN_BASE) & 15))
         sim_die("call of an unknown function", pc, 0);
      fns[idx].calls++;
      if (fns[idx].sig == SH2PPC_SIG_CTX)
         ((void (FASTCALL *)(SH2_struct *))fns[idx].fn)((SH2_struct *)host_of(R[3], pc));
      else
         ((void (*)(void *))fns[idx].fn)(host_of(R[3], pc));
   }
   // what a C function may destroy is destroyed
   R[0] = 0xDEAD0000;
   R[3] = ret;
   for (i = 4; i <= 12; i++)
      R[i] = 0xDEAD0000 + i;
   CTR = 0xDEAD00C7;
   CA = 1;
   CR = (CR & 0x00FFF000) | 0x5A000A5A;   // cr0, cr1, cr5-cr7; cr2-cr4 are kept by callees
}

//////////////////////////////////////////////////////////////////////////////

static INLINE u32 mask(int mb, int me)
{
   const u32 a = 0xFFFFFFFFu >> mb, b = 0xFFFFFFFFu << (31 - me);
   return mb <= me ? (a & b) : (a | b);
}

static INLINE u32 rotl(u32 v, int n)
{
   return n ? (v << n) | (v >> (32 - n)) : v;
}

static INLINE void set_cr(int crf, u32 bits)
{
   const int sh = (7 - crf) * 4;
   CR = (CR & ~(0xFu << sh)) | (bits << sh);
}

static INLINE void cr0_of(u32 v)
{
   set_cr(0, (s32)v < 0 ? 8 : v ? 4 : 2);
}

//////////////////////////////////////////////////////////////////////////////

u32 sh2ppc_sim_run(u32 pc, u32 r3, u32 r4, u32 r5)
{
   const sh2ppc_region *code = NULL;
   int i;

   for (i = 0; i < n_regions; i++)
      if (regions[i].kind == SIMR_CODE)
         code = &regions[i];
   for (i = 0; i < n_regions; i++)
      if (regions[i].kind == SIMR_STACK)
         R[1] = regions[i].base + regions[i].size - 64;
   if (!code)
      sim_die("no code region", pc, 0);
   {
      static int once;
      if (!once)
      {
         once = 1;
         if (getenv("SH2SIM_CALLS"))
         {
            report = 1;
            atexit(call_report);
         }
      }
   }
   R[3] = r3;
   R[4] = r4;
   R[5] = r5;
   LR = SIM_MAGIC_LR;
   sh2ppc_sim_count[3]++;

   for (;;)
   {
      u32 insn, a, b, v;
      int rd, ra, rb, rc;
      s32 simm;
      u32 uimm;

      if (pc == SIM_MAGIC_LR)
         return R[3];
      if (pc >= SIM_FN_BASE && pc < SIM_FN_BASE + 0x10000000u)
      {
         sh2ppc_sim_count[2]++;
         host_call(pc);
         pc = LR;
         continue;
      }
      if (pc - code->base >= code->size || (pc & 3))
         sim_die("execution outside the code cache", pc, 0);
      insn = ((u32 *)code->host)[(pc - code->base) >> 2];
      sh2ppc_sim_count[pc < sh2ppc_sim_stub_end]++;
      if (report && pc < sh2ppc_sim_stub_end)
      {
         for (i = SIM_STUBS - 1; i > 0 && pc < sh2ppc_sim_stub_start[i]; i--)
            ;
         stub_count[i]++;
      }
      if (sh2ppc_count && sh2ppc_sim_entry && sh2ppc_sim_entry[(pc - code->base) >> 2])
         sh2blk_count_run(sh2ppc_sim_entry[(pc - code->base) >> 2]);
      rd = (insn >> 21) & 31;
      ra = (insn >> 16) & 31;
      rb = (insn >> 11) & 31;
      rc = insn & 1;
      simm = (s32)(s16)insn;
      uimm = insn & 0xFFFF;
      pc += 4;

      switch (insn >> 26)
      {
         case 10:   // cmpli
            a = R[ra];
            set_cr(rd >> 2, a < uimm ? 8 : a > uimm ? 4 : 2);
            break;
         case 11:   // cmpi
            set_cr(rd >> 2, (s32)R[ra] < simm ? 8 : (s32)R[ra] > simm ? 4 : 2);
            break;
         case 12:   // addic
            a = R[ra];
            R[rd] = a + (u32)simm;
            CA = R[rd] < a;
            break;
         case 14:   // addi
            R[rd] = (ra ? R[ra] : 0) + (u32)simm;
            break;
         case 15:   // addis
            R[rd] = (ra ? R[ra] : 0) + ((u32)simm << 16);
            break;
         case 16:   // bc
         {
            const int bo = rd, bi = ra;
            int ok;
            if (!(bo & 4))
               sim_die("bc with the count register", pc - 4, insn);
            ok = (bo & 16) || (int)((CR >> (31 - bi)) & 1) == ((bo >> 3) & 1);
            if (insn & 2)
               sim_die("absolute bc", pc - 4, insn);
            if (rc)
               LR = pc;
            if (ok)
               pc = pc - 4 + (u32)(s32)(s16)(insn & 0xFFFC);
            break;
         }
         case 18:   // b
         {
            s32 li = insn & 0x03FFFFFC;
            if (li & 0x02000000)
               li |= 0xFC000000;
            if (insn & 2)
               sim_die("absolute b", pc - 4, insn);
            if (rc)
               LR = pc;
            pc = pc - 4 + (u32)li;
            break;
         }
         case 19:
            switch ((insn >> 1) & 0x3FF)
            {
               case 33: case 193: case 289: case 449:   // crnor, crxor, creqv, cror
               {
                  const u32 x = (CR >> (31 - ra)) & 1, y = (CR >> (31 - rb)) & 1;
                  const int xo = (insn >> 1) & 0x3FF;
                  const u32 z = xo == 33 ? !(x | y) : xo == 193 ? x ^ y : xo == 289 ? !(x ^ y) : x | y;
                  CR = (CR & ~(0x80000000u >> rd)) | (z << (31 - rd));
                  break;
               }
               case 16:    // bclr
                  if ((rd & 0x14) != 0x14)
                     sim_die("conditional bclr", pc - 4, insn);
                  a = LR;
                  if (rc)
                     LR = pc;
                  pc = a & ~3u;
                  break;
               case 528:   // bcctr
                  if ((rd & 0x14) != 0x14)
                     sim_die("conditional bcctr", pc - 4, insn);
                  if (rc)
                     LR = pc;
                  pc = CTR & ~3u;
                  break;
               default:
                  sim_die("unknown instruction (19)", pc - 4, insn);
            }
            break;
         case 20:   // rlwimi
            v = mask((insn >> 6) & 31, (insn >> 1) & 31);
            R[ra] = (rotl(R[rd], rb) & v) | (R[ra] & ~v);
            if (rc)
               cr0_of(R[ra]);
            break;
         case 21:   // rlwinm
            R[ra] = rotl(R[rd], rb) & mask((insn >> 6) & 31, (insn >> 1) & 31);
            if (rc)
               cr0_of(R[ra]);
            break;
         case 24: R[ra] = R[rd] | uimm; break;            // ori
         case 25: R[ra] = R[rd] | (uimm << 16); break;    // oris
         case 26: R[ra] = R[rd] ^ uimm; break;            // xori
         case 27: R[ra] = R[rd] ^ (uimm << 16); break;    // xoris
         case 28: R[ra] = R[rd] & uimm; cr0_of(R[ra]); break;            // andi.
         case 29: R[ra] = R[rd] & (uimm << 16); cr0_of(R[ra]); break;    // andis.
         case 31:
         {
            const int xo = (insn >> 1) & 0x3FF;
            a = R[ra];
            b = R[rb];
            switch (xo)
            {
               case 0:     // cmp
                  set_cr(rd >> 2, (s32)a < (s32)b ? 8 : (s32)a > (s32)b ? 4 : 2);
                  break;
               case 32:    // cmpl
                  set_cr(rd >> 2, a < b ? 8 : a > b ? 4 : 2);
                  break;
               case 19:    // mfcr
                  R[rd] = CR;
                  break;
               case 144:   // mtcrf
               {
                  const u32 fxm = (insn >> 12) & 0xFF;
                  u32 m = 0;
                  int f;
                  for (f = 0; f < 8; f++)
                     if (fxm & (0x80 >> f))
                        m |= 0xF0000000u >> (f * 4);
                  CR = (CR & ~m) | (R[rd] & m);
                  break;
               }
               case 339:   // mfspr
               case 467:   // mtspr
               {
                  const int spr = ((insn >> 16) & 31) | (((insn >> 11) & 31) << 5);
                  u32 *p = spr == 8 ? &LR : spr == 9 ? &CTR : NULL;
                  if (!p)
                     sim_die("unknown SPR", pc - 4, insn);
                  if (xo == 339)
                     R[rd] = *p;
                  else
                     *p = R[rd];
                  break;
               }
               case 23:  R[rd] = load((ra ? a : 0) + b, 4, pc - 4); break;                    // lwzx
               case 87:  R[rd] = load((ra ? a : 0) + b, 1, pc - 4); break;                    // lbzx
               case 279: R[rd] = load((ra ? a : 0) + b, 2, pc - 4); break;                    // lhzx
               case 343: R[rd] = (u32)(s32)(s16)load((ra ? a : 0) + b, 2, pc - 4); break;     // lhax
               case 151: store((ra ? a : 0) + b, 4, R[rd], pc - 4); break;                    // stwx
               case 215: store((ra ? a : 0) + b, 1, R[rd], pc - 4); break;                    // stbx
               case 407: store((ra ? a : 0) + b, 2, R[rd], pc - 4); break;                    // sthx
               // logical: the source is in the "rd" field, the destination in "ra"
               case 28:  v = R[rd] & b; goto logical;       // and
               case 60:  v = R[rd] & ~b; goto logical;      // andc
               case 444: v = R[rd] | b; goto logical;       // or
               case 316: v = R[rd] ^ b; goto logical;       // xor
               case 124: v = ~(R[rd] | b); goto logical;    // nor
               case 954: v = (u32)(s32)(s8)R[rd]; goto logical;    // extsb
               case 922: v = (u32)(s32)(s16)R[rd]; goto logical;   // extsh
               case 26:    // cntlzw
                  v = 0;
                  while (v < 32 && !(R[rd] & (0x80000000u >> v)))
                     v++;
                  goto logical;
               case 824:   // srawi
                  v = (u32)((s32)R[rd] >> rb);
                  CA = (s32)R[rd] < 0 && rb && (R[rd] & ((1u << rb) - 1));
               logical:
                  R[ra] = v;
                  if (rc)
                     cr0_of(v);
                  break;
               default:
                  if (insn & 0x400)
                     sim_die("arithmetic with OE", pc - 4, insn);
                  switch (xo & 0x1FF)
                  {
                     case 266: v = a + b; break;                                   // add
                     case 40:  v = b - a; break;                                   // subf
                     case 104: v = 0 - a; break;                                   // neg
                     case 235: v = a * b; break;                                   // mullw
                     case 75:  v = (u32)(((s64)(s32)a * (s64)(s32)b) >> 32); break;   // mulhw
                     case 11:  v = (u32)(((u64)a * (u64)b) >> 32); break;           // mulhwu
                     default:
                        sim_die("unknown instruction (31)", pc - 4, insn);
                        v = 0;
                  }
                  R[rd] = v;
                  if (rc)
                     cr0_of(v);
            }
            break;
         }
         case 32: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 4, pc - 4); break;                  // lwz
         case 34: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 1, pc - 4); break;                  // lbz
         case 40: R[rd] = load((ra ? R[ra] : 0) + (u32)simm, 2, pc - 4); break;                  // lhz
         case 42: R[rd] = (u32)(s32)(s16)load((ra ? R[ra] : 0) + (u32)simm, 2, pc - 4); break;   // lha
         case 36: store((ra ? R[ra] : 0) + (u32)simm, 4, R[rd], pc - 4); break;                  // stw
         case 38: store((ra ? R[ra] : 0) + (u32)simm, 1, R[rd], pc - 4); break;                  // stb
         case 44: store((ra ? R[ra] : 0) + (u32)simm, 2, R[rd], pc - 4); break;                  // sth
         case 37:   // stwu
            a = R[ra] + (u32)simm;
            store(a, 4, R[rd], pc - 4);
            R[ra] = a;
            break;
         default:
            sim_die("unknown instruction", pc - 4, insn);
      }
   }
}

#endif
