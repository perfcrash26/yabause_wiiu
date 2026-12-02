/*  SH-2 to PowerPC recompiler for the block cache of sh2blk.c (sh2_block 4 and 5).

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

/*! \file sh2ppc.c
    \brief Code generator. What it does and the rules it keeps are in sh2ppc.h and sh2blk.h.

    The instruction encoders in ppcemit/ come from the nullDC4Wii / nulldc_wiiu emitter (MIT licence, see
    ppcemit/LICENSE.nulldc); the handling of the Wii U codegen area (write/execute switching, cache flushes,
    veneers for far calls) follows nulldc_wiiu's wiiu/codegen_wiiu.cpp.
*/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "sh2int.h"
#include "sh2blk.h"
#include "sh2ppc.h"
#include "memory.h"

#include "sh2ppc_host.h"

#if defined(__wut__) && !defined(SH2PPC_PLAIN_MEMORY)
#define BACKEND_WIIU 1   /* generated code runs on the host CPU, in memory from the platform layer (sh2ppc_host.h) */
#else
#define SH2PPC_SIM_COUNTS 1
#endif

u8 sh2ppc_kind[0x10000];
const char *const sh2ppc_kind_name[SH2K_COUNT] = {
   "?",
#define SH2PPC_X(n) #n,
   SH2PPC_OPS(SH2PPC_X)
#undef SH2PPC_X
};
int sh2ppc_native_max = 255;
int sh2ppc_opt = 511;
int sh2ppc_pin = 0;
int sh2ppc_count = 0;
u64 sh2ppc_stats[SH2PPC_ST_COUNT];
u64 sh2ppc_hist[SH2K_COUNT];
u64 sh2ppc_reguse[16];

#ifdef SH2PPC_SIM
const char *const sh2ppc_sim_stub_name[SIM_STUBS] = { "run", "exit", "dispatch", "call handler", "read byte", "read word",
                                                      "read long", "write byte", "write word", "write long", "veneers" };
#endif

int sh2ppc_kind_count(void)
{
   return SH2K_COUNT;
}

void sh2ppc_count_regs(u32 insn)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, lo = insn & 15;
   int un = 0, um = 0, u0 = 0;

   switch (insn >> 12)
   {
      case 0:
         if (lo == 2 || lo == 3 || lo == 10 || (insn & 0xFF) == 0x29)
            un = 1;
         else if (lo == 7 || lo == 15)
            un = um = 1;
         else if ((lo >= 4 && lo <= 6) || (lo >= 12 && lo <= 14))
            un = um = u0 = 1;
         break;
      case 1: case 2: case 3: case 5: case 6:
         un = um = 1;
         break;
      case 4:
         un = 1;
         um = lo == 15;
         break;
      case 7: case 9: case 13: case 14:
         un = 1;
         break;
      case 8:
         if (n == 0 || n == 1 || n == 4 || n == 5)
            um = u0 = 1;
         else if (n == 8)
            u0 = 1;
         break;
      case 12:
         u0 = n != 3;
         break;
   }
   sh2ppc_reguse[n] += un;
   sh2ppc_reguse[m] += um;
   sh2ppc_reguse[0] += u0;
}

int sh2ppc_stat_count(void)
{
   return SH2PPC_ST_COUNT;
}

// what the simulator counted (zeros where the code runs for real); resets the counters
void sh2ppc_host_counts(u64 *out)
{
   int i;

   for (i = 0; i < 4; i++)
   {
#ifdef SH2PPC_SIM_COUNTS
      out[i] = sh2ppc_sim_count[i];
      sh2ppc_sim_count[i] = 0;
#else
      out[i] = 0;
#endif
   }
}

enum { OPT_FASTMEM = 1, OPT_LWRAM = 2, OPT_BRANCH = 4, OPT_SLOT = 8, OPT_LINK = 16, OPT_IND = 32, OPT_PIN = 64, OPT_STUBMEM = 128, OPT_TCR = 256 };

//////////////////////////////////////////////////////////////////////////////
// Emission buffer. A block (or the stubs) is first written here and then copied to the code cache; the
// encoders need the final address for branches out of the buffer, so the destination is fixed first.

#define BUF_WORDS 8192
#define COLD_MAX 256

static void sh2ppc_emit_word(u32 insn);
#define ppc_emit sh2ppc_emit_word
#include "ppcemit/ppc_emitter.h"

enum { COLD_EXIT, COLD_RD, COLD_WR, COLD_LINK };

// A read stub returns to the word after the call when it did the load itself and RD_RET_WORDS further on
// after a C function (then the block may have been discarded); a write stub the same, one word on.
#define RD_RET_WORDS 3

typedef struct
{
   int type;
   int site;        // index of the branch that leads here
   int site2;       // COLD_LINK: the jump that is patched when the branch is linked
   int ar, vr;      // COLD_RD / COLD_WR: the registers that hold the address and the value
   int pend;        // COLD_RD / COLD_WR: cycles pending before the instruction
   int resume;      // index to go back to
   int size;        // COLD_RD / COLD_WR: 1, 2, 4
   int dest;        // COLD_RD: offset in regs of the destination
   int deadchk;     // test the dead byte after the call
   int plain;       // the exit: everything is in memory already
   int k;           // the exit: return value
   u32 pc;          // the exit: PC to store
   int cyc;         // the exit: cycles to add
   u32 insn;        // the exit: last instruction
   sh2blk_fn fn;    // COLD_RD: the handler that runs instead for addresses on the CD block
} cold_rec;

static struct
{
   u32 buf[BUF_WORDS];
   int P;
   int overflow;
   u32 org;         // word index in the code cache the buffer will be copied to
   // state of the block being compiled
   int pend;        // cycles the code so far has not added to sh->cycles yet
   int pc_mem;      // regs.PC holds the PC of the next instruction
   int insn_mem;    // sh->instruction holds the last instruction
   int in_slot, is_last, idx;
   sh2blk_fn fn;    // handler of the instruction being compiled
   u32 dead_addr;
   sh2blk *b;
   int nlink;
   int link_site[2];
   cold_rec cold[COLD_MAX];
   int ncold;
} J;

static void sh2ppc_emit_word(u32 insn)
{
   if (J.P < BUF_WORDS)
      J.buf[J.P++] = insn;
   else
      J.overflow = 1;
}

//////////////////////////////////////////////////////////////////////////////
// Code cache

#define STUB_WORDS 1024
#define VENEER_MAX 512
#define BLOCKS0 (STUB_WORDS + VENEER_MAX * 4)

static u32 *cc_host;       // the cache
static u32 cc_base;        // its address as generated code sees it
static u32 cc_words;
static u32 cc_used;
static int cc_state;       // 0 not tried, 1 ready, -1 not available
static u32 veneer_target[VENEER_MAX];
static int veneer_count;
static int stub_opt = -1, stub_pin = -1;
static u32 stub_run, stub_exit, stub_exit_pc, stub_exit_pc0, stub_exit_cyc, stub_dispatch, stub_miss, stub_callh;
static u32 stub_rd[5], stub_wr[5];
static int running;        // generated code is on the stack
extern u8 *sh2blk_arena_base(u32 *size);

// The indirect-branch cache: JC_N pairs {PC, address of the block's code}, direct mapped by PC bits 1-13. An
// empty entry has a PC that is never looked up successfully (its code is the miss path anyway). The table is
// aligned to its size, so generated code forms the address of an entry with lis + rlwimi.
#define JC_N 8192
static u32 jc_mem[JC_N * 4];
static u32 *jc;
#define JC_IDX(pc) (((pc) >> 1) & (JC_N - 1))

#ifdef BACKEND_WIIU

static u32 A(const void *p) { return (u32)(uintptr_t)p; }
static u32 fn_addr(void *fn, UNUSED int sig) { return (u32)(uintptr_t)fn; }
static u32 wram_var_addr(int low) { return (u32)(uintptr_t)(low ? &LowWram : &HighWram); }
static u32 jc_addr(void) { return (u32)(uintptr_t)jc; }

static const sh2ppc_host_ops *host_ops;

static int cc_alloc(void)
{
   void *a = NULL;
   uint32_t s = 0;

   if (!host_ops || !host_ops->area(&a, &s) || !a || s < (BLOCKS0 + 0x10000) * 4)
      return -1;
   cc_host = (u32 *)a;
   cc_base = (u32)(uintptr_t)a;
   cc_words = s / 4;
   if (cc_words > (16u << 20) / 4)
      cc_words = (16u << 20) / 4;
   return 0;
}

static void cc_commit(u32 org, const u32 *src, int n)
{
   host_ops->commit(cc_host + org, src, n);
}

#else

#define SIM_CODE_BASE  0x30000000u
#define SIM_HW_BASE    0x20000000u
#define SIM_LW_BASE    0x21000000u
#define SIM_PAGES_BASE 0x22000000u
#define SIM_ARENA_BASE 0x23000000u
#define SIM_VARS_BASE  0x24000000u
#define SIM_STACK_BASE 0x25000000u
#define SIM_CTX_BASE   0x10000000u
#define SIM_JC_BASE    0x26000000u

static u8 **sim_vars[2] = { &HighWram, &LowWram };
static u32 sim_stack[0x1000];
static void *sim_ctx[4];
static u8 *sim_hw, *sim_lw, *sim_arena;

static void sim_sync(void)
{
   u32 size;
   u8 *a = sh2blk_arena_base(&size);

   if (sim_hw != HighWram)
      sh2ppc_sim_region(SIM_HW_BASE, 0x100000 + 8, sim_hw = HighWram, SIMR_T2);
   if (sim_lw != LowWram)
      sh2ppc_sim_region(SIM_LW_BASE, 0x100000 + 8, sim_lw = LowWram, SIMR_T2);
   if (sim_arena != a)
      sh2ppc_sim_region(SIM_ARENA_BASE, size, sim_arena = a, SIMR_BYTES);
}

static u32 sim_ctx_addr(SH2_struct *sh)
{
   int i;

   for (i = 0; i < 4; i++)
   {
      if (sim_ctx[i] == sh)
         return SIM_CTX_BASE + i * 0x01000000u;
      if (!sim_ctx[i])
         break;
   }
   if (i == 4)
      i = 0;
   sim_ctx[i] = sh;
   sh2ppc_sim_region(SIM_CTX_BASE + i * 0x01000000u, sizeof(SH2_struct), sh, SIMR_CTX);
   return SIM_CTX_BASE + i * 0x01000000u;
}

static u32 A(const void *p) { return sh2ppc_sim_addr(p); }
static u32 fn_addr(void *fn, int sig) { return sh2ppc_sim_fn(fn, sig); }
static u32 wram_var_addr(int low) { return SIM_VARS_BASE + low * 4; }
static u32 jc_addr(void) { return SIM_JC_BASE; }

static int cc_alloc(void)
{
   cc_words = (8u << 20) / 4;
   cc_host = (u32 *)malloc(cc_words * 4);
   if (!cc_host)
      return -1;
   cc_base = SIM_CODE_BASE;
   sh2ppc_sim_region(SIM_CODE_BASE, cc_words * 4, cc_host, SIMR_CODE);
   sh2ppc_sim_stub_end = SIM_CODE_BASE + BLOCKS0 * 4;
   sh2ppc_sim_region(SIM_PAGES_BASE, sizeof(sh2blk_pages), sh2blk_pages, SIMR_BYTES);
   sh2ppc_sim_region(SIM_VARS_BASE, 8, sim_vars, SIMR_VARS);
   sh2ppc_sim_region(SIM_STACK_BASE, sizeof(sim_stack), sim_stack, SIMR_STACK);
   sh2ppc_sim_region(SIM_JC_BASE, JC_N * 8, jc, SIMR_WORDS);
   sh2ppc_sim_entry = (u32 *)calloc(cc_words, sizeof(u32));
   return 0;
}

static void cc_commit(u32 org, const u32 *src, int n)
{
   memcpy(cc_host + org, src, n * 4);
}

#endif

static INLINE u32 here(void)
{
   return cc_base + (J.org + J.P) * 4;
}

//////////////////////////////////////////////////////////////////////////////
// Small emit helpers. Register use in generated code:
//   r31 the SH2_struct, r30 &sh->regs, r29 the cycle count (sh->cycles is stale while generated code runs,
//   except around calls of C), r28 High Work RAM, r27 sh2blk_pages, r26 the cycle budget of this run
//   r0, r3-r12 scratch (all lost in a call), r1 the stack frame of the entry stub
// r0 is never used as a base or as the first operand of addi/addis: there it means zero.

enum { RCTX = 31, RREG = 30, RCYC = 29, RHW = 28, RPG = 27, RBUD = 26 };

// the frame of the entry stub: 8 and 12 are scratch slots of the stubs, 16 the caller's CR, 24.. the saved r14-r31
#define FRAME 96
#define FRAME_LR (FRAME + 4)
#define FRAME_T0 8
#define FRAME_T1 12
#define FRAME_CR 16
#define FRAME_SAVE(r) (24 + ((r) - 14) * 4)

#define OFF_SR   ((int)offsetof(sh2regs_struct, SR))
#define OFF_GBR  ((int)offsetof(sh2regs_struct, GBR))
#define OFF_VBR  ((int)offsetof(sh2regs_struct, VBR))
#define OFF_MACH ((int)offsetof(sh2regs_struct, MACH))
#define OFF_MACL ((int)offsetof(sh2regs_struct, MACL))
#define OFF_PR   ((int)offsetof(sh2regs_struct, PR))
#define OFF_PC   ((int)offsetof(sh2regs_struct, PC))
// cycles and instruction, from &sh->regs
#define OFF_CYC  ((int)offsetof(SH2_struct, cycles) - (int)offsetof(SH2_struct, regs))
#define OFF_INSN ((int)offsetof(SH2_struct, instruction) - (int)offsetof(SH2_struct, regs))
#define OFF_FTCSR ((int)offsetof(SH2_struct, onchip.FTCSR) - (int)offsetof(SH2_struct, regs))
#define OFF_DATA ((int)offsetof(SH2_struct, DataArray) - (int)offsetof(SH2_struct, regs))

#define LD(h, n)    ppc_lwz(h, RREG, (n) * 4)
#define ST(h, n)    ppc_stw(h, RREG, (n) * 4)
#define LDX(h, off) ppc_lwz(h, RREG, off)
#define STX(h, off) ppc_stw(h, RREG, off)

#define LO16(v) ((s32)(s16)(v))
#define HA16(v) ((((u32)(v)) - (u32)LO16(v)) >> 16)

static void li32(int d, u32 v)
{
   if ((s32)v >= -32768 && (s32)v <= 32767)
      ppc_li(d, v);
   else
   {
      ppc_lis(d, v >> 16);
      if (v & 0xFFFF)
         ppc_ori(d, d, v & 0xFFFF);
   }
}

// d = a + off (a is not r0)
static void lea(int d, int a, u32 off)
{
   if ((s32)off >= -32768 && (s32)off <= 32767)
      ppc_addi(d, a, off);
   else
   {
      ppc_addis(d, a, HA16(off));
      ppc_addi(d, d, LO16(off));
   }
}

static void jmp_abs(u32 target, int lk)
{
   s32 off = (s32)(target - here());
   ppc_bx((u32)off >> 2, 0, lk);
}

// a conditional branch whose target comes later; returns its index
static int bc_fwd(int bo, int bi)
{
   ppc_bcx(bo, bi, 0, 0, 0);
   return J.P - 1;
}

static int b_fwd(void)
{
   ppc_bx(0, 0, 0);
   return J.P - 1;
}

static void patch(int site, int target)
{
   s32 off = (target - site) * 4;

   if (site >= BUF_WORDS)
      return;
   if ((J.buf[site] >> 26) == 18)
      J.buf[site] = (J.buf[site] & ~0x03FFFFFCu) | ((u32)off & 0x03FFFFFC);
   else
      J.buf[site] = (J.buf[site] & ~0xFFFCu) | ((u32)off & 0xFFFC);
}

static void b_to(int target)
{
   ppc_bx((u32)((target - J.P) * 4) >> 2, 0, 0);
}

static void bc_to(int bo, int bi, int target)
{
   ppc_bcx(bo, bi, (u32)((target - J.P) * 4) >> 2, 0, 0);
}

static u32 veneer(u32 target)
{
   u32 v[4];
   int i;

   for (i = 0; i < veneer_count; i++)
      if (veneer_target[i] == target)
         return cc_base + (STUB_WORDS + i * 4) * 4;
   if (veneer_count == VENEER_MAX)
   {
      J.overflow = 1;
      return cc_base;
   }
   v[0] = 0x3D800000 | (target >> 16);       // lis   r12,target@h
   v[1] = 0x618C0000 | (target & 0xFFFF);    // ori   r12,r12,target@l
   v[2] = 0x7D8903A6;                        // mtctr r12
   v[3] = 0x4E800420;                        // bctr
   cc_commit(STUB_WORDS + veneer_count * 4, v, 4);
   veneer_target[veneer_count] = target;
   return cc_base + (STUB_WORDS + veneer_count++ * 4) * 4;
}

// call a C function; b and bl reach +-32 MB, anything further goes through a veneer
static void call_addr(u32 target)
{
   s32 off = (s32)(target - here());

   if (off < -0x01FFFFFC || off > 0x01FFFFFC)
      target = veneer(target);
   jmp_abs(target, 1);
}

//////////////////////////////////////////////////////////////////////////////
// Guest registers in host registers (OPT_PIN). pin_host[n] is the host register that holds Rn while generated
// code runs, 0 when Rn stays in the context; pin_sr is the same for SR. They are loaded when C starts generated
// code and written back when it returns; around a call of a handler or of a memory write function the stubs
// write all of them to the context and read all of them back (the callee may read or change any). Memory
// read functions are called without that: none of them looks at the registers.

static u8 pin_host[16];
static int pin_sr;

// T in the condition register (OPT_TCR, with SR in a host register): while generated code runs, T is CR bit
// TBIT and bit 0 of the SR register is stale. A compare sets the bit directly and bt/bf branch on it. The bit
// is folded into SR wherever SR is written to the context or read as a whole, and set from SR where SR is
// read back. cr2 is one of the fields C functions keep.
#define TBIT 10   /* cr2 EQ */
static int t_cr;

static void cr_op(int xo, int bt, int ba, int bb)
{
   ppc_emit(0x4C000000u | ((u32)bt << 21) | ((u32)ba << 16) | ((u32)bb << 11) | ((u32)xo << 1));
}
#define CR_MOVE(bt, ba) cr_op(449, bt, ba, ba)   /* cror */
#define CR_NOT(bt, ba)  cr_op(33, bt, ba, ba)    /* crnor */
#define CR_SET(bt)      cr_op(289, bt, bt, bt)   /* creqv */
#define CR_CLR(bt)      cr_op(193, bt, bt, bt)   /* crxor */

// T = (host register h == v)
static void t_eq(int h, int v)
{
   ppc_cmpi(2, h, v, 0);
}

// the SR register gets the T bit
static void t_to_sr(void)
{
   ppc_mfcr(0);
   ppc_rlwimi(pin_sr, 0, TBIT + 1, 31, 31);
}

// SR first, then the guest registers by how often the two test games use them, into r25 down to r14
static void pin_setup(void)
{
   static const u8 order[16] = { 0, 15, 4, 1, 2, 3, 5, 6, 14, 7, 13, 12, 8, 11, 10, 9 };
   const int mask = sh2ppc_pin ? sh2ppc_pin : 0x1FFFF;
   int i, h = 25;

   memset(pin_host, 0, sizeof(pin_host));
   pin_sr = 0;
   t_cr = 0;
   if (!(sh2ppc_opt & OPT_PIN))
      return;
   if (mask & 0x10000)
      pin_sr = h--;
   t_cr = pin_sr && (sh2ppc_opt & OPT_TCR);
   for (i = 0; i < 16 && h >= 14; i++)
      if ((mask >> order[i]) & 1)
         pin_host[order[i]] = h--;
}

// guest register n for reading: its host register, or scratch loaded from the context
static int rr(int n, int scratch)
{
   if (pin_host[n])
      return pin_host[n];
   LD(scratch, n);
   return scratch;
}

// the register to compute a new value of guest register n into; rdone() after it is there
static int rw(int n, int scratch)
{
   return pin_host[n] ? pin_host[n] : scratch;
}

static void rdone(int n, int h)
{
   if (!pin_host[n])
      ST(h, n);
}

// Rn = host register h
static void rset(int n, int h)
{
   if (!pin_host[n])
      ST(h, n);
   else if (pin_host[n] != h)
      ppc_mr(pin_host[n], h);
}

// the same by offset in regs, for SR, GBR, VBR, MACH, MACL and PR too
static int xr(int off, int scratch)
{
   if (off < 64)
      return rr(off / 4, scratch);
   if (off == OFF_SR && pin_sr)
   {
      if (t_cr)
         t_to_sr();
      return pin_sr;
   }
   LDX(scratch, off);
   return scratch;
}

static int xw(int off, int scratch)
{
   if (off < 64)
      return rw(off / 4, scratch);
   return off == OFF_SR && pin_sr ? pin_sr : scratch;
}

static void xdone(int off, int h)
{
   if (off < 64)
      rdone(off / 4, h);
   else if (!(off == OFF_SR && pin_sr))
      STX(h, off);
}

static void set_t(int h)   // T = h (0 or 1)
{
   const int s = xr(OFF_SR, 9);

   ppc_rlwimi(s, h, 0, 31, 31);
   xdone(OFF_SR, s);
}

// the cycles of the instructions so far go into the cycle register
static void flush_cycles(void)
{
   if (J.pend)
   {
      ppc_addi(RCYC, RCYC, J.pend);
      J.pend = 0;
   }
}

static void set_insn(u32 insn)
{
   ppc_li(0, (s16)insn);
   ppc_sth(0, RREG, OFF_INSN);
}

// call the handler fn(sh): the stub writes the cycle count (and the guest registers) to the context before the
// call and reads them back after it
static void call_handler(void *fn)
{
   li32(12, fn_addr(fn, SH2PPC_SIG_CTX));
   jmp_abs(stub_callh, 1);
}

static cold_rec *cold_new(int type, int site);

// THE END OF A BLOCK. sh2blk.c: "while (cycles < budget) run the block at PC". Generated code does the same
// test with the same numbers and goes on to the next block itself when it can.

// The next PC is only known when the code runs; it is in regs.PC, "instruction" is in memory and the cycles
// are in the cycle register. The dispatch stub tests the budget and looks the block up.
static void end_dispatch(void)
{
   LDX(3, OFF_PC);
   jmp_abs(stub_dispatch, 0);
}

// The next PC is pc: test the budget and jump to that block. The jump leads to the block's own way out (a
// lookup by C, which then patches the jump) until it is linked.
static void end_link(u32 pc, int cyc, u32 insn)
{
   cold_rec *c;

   if (cyc)
      ppc_addi(RCYC, RCYC, cyc);
   ppc_cmplw(RCYC, RBUD);
   c = cold_new(COLD_LINK, bc_fwd(BO_FALSE, BI_CR0_LT));
   c->site2 = b_fwd();
   c->pc = pc;
   c->insn = insn;
   c->k = -1;
   if (J.nlink < 2)
   {
      c->k = J.nlink;
      J.link_site[J.nlink++] = c->site2;
   }
}

// leave for C with the block stopped after k instructions: everything is in memory but the cycle count
static void exit_plain(int k)
{
   if (k == 0)
   {
      end_dispatch();
      return;
   }
   ppc_li(3, k);
   jmp_abs(stub_exit, 0);
}

static void exit_full(int k, u32 pc, int cyc, u32 insn)
{
   if (k == 0)
   {
      end_link(pc, cyc, insn);
      return;
   }
   li32(4, pc);
   ppc_li(5, cyc);
   ppc_li(6, (s16)insn);
   ppc_li(3, k);
   jmp_abs(stub_exit_pc, 0);
}

static void exit_cyc(int k, int cyc, u32 insn)   // PC is in memory
{
   if (k == 0)
   {
      if (cyc)
         ppc_addi(RCYC, RCYC, cyc);
      set_insn(insn);
      end_dispatch();
      return;
   }
   ppc_li(5, cyc);
   ppc_li(6, (s16)insn);
   ppc_li(3, k);
   jmp_abs(stub_exit_cyc, 0);
}

static cold_rec *cold_new(int type, int site)
{
   cold_rec *c;

   if (J.ncold == COLD_MAX)
   {
      J.overflow = 1;
      return &J.cold[0];
   }
   c = &J.cold[J.ncold++];
   memset(c, 0, sizeof(*c));
   c->type = type;
   c->site = site;
   return c;
}

// the exit taken when the block turns out to be dead after instruction J.idx, which ends with PC = pc and
// cyc cycles pending
static void cold_set_exit(cold_rec *c, int k, u32 pc, int cyc, u32 insn, int plain)
{
   c->k = k;
   c->pc = pc;
   c->cyc = cyc;
   c->insn = insn;
   c->plain = plain;
}

static void dead_test(void)   // sets cr0: EQ when the block is alive
{
   ppc_lis(12, HA16(J.dead_addr));
   ppc_lbz(0, 12, LO16(J.dead_addr));
   ppc_cmpwi(0, 0);
}

//////////////////////////////////////////////////////////////////////////////
// Memory access. The address is in host register ar, the value of a store in vr (scratch or the host
// registers of guest registers); the slow paths move them to r4 and r5.

// what follows the raw value of a load in r3: extend it and put it in the register at dest in regs
static void load_tail(int size, int dest, int extended)
{
   const int d = xw(dest, 3);

   if (!extended && size == 1)
      ppc_extsb(d, 3);
   else if (!extended && size == 2)
      ppc_extsh(d, 3);
   else if (d != 3)
      ppc_mr(d, 3);
   xdone(dest, d);
}

static void emit_load(int size, int ar, int dest, u32 pc_after, int cyc_after, u32 insn)
{
   cold_rec *c;
   int site;

   if (sh2ppc_opt & OPT_FASTMEM)
   {
      const int d = xw(dest, 3);

      ppc_xoris(0, ar, 0x0600);
      ppc_andis(0, 0, 0xCE00);
      site = bc_fwd(BO_FALSE, BI_CR0_EQ);
      ppc_rlwinm(5, ar, 0, 12, 31);
      if (size == 1)
      {
         ppc_lbzx(d, RHW, 5);
         ppc_extsb(d, d);
      }
      else if (size == 2)
         ppc_lhax(d, RHW, 5);
      else
         ppc_lwzx(d, RHW, 5);
      xdone(dest, d);
   }
   else
      site = b_fwd();
   c = cold_new(COLD_RD, site);
   c->resume = J.P;
   c->size = size;
   c->dest = dest;
   c->ar = ar;
   c->pend = J.pend;
   c->deadchk = !J.in_slot && !J.is_last;
   cold_set_exit(c, J.idx + 1, pc_after, cyc_after, insn, 0);
}

static void emit_store(int size, int ar, int vr, u32 pc_after, int cyc_after, u32 insn)
{
   cold_rec *c;
   int site, site2 = -1;

   if (sh2ppc_opt & OPT_FASTMEM)
   {
      if (size == 1)
      {
         ppc_xoris(0, ar, 0x0600);
         ppc_andis(0, 0, 0xCE00);
      }
      else
      {
         // the top byte and the low address bits side by side: an unaligned store takes the slow path, so
         // one page count covers the store
         ppc_rlwinm(0, ar, 8, 22, 31);
         ppc_andi(0, 0, size == 2 ? 0x1CE : 0x3CE);
         ppc_cmplwi(0, 0x006);
      }
      site = bc_fwd(BO_FALSE, BI_CR0_EQ);
      ppc_rlwinm(6, ar, 0, 12, 31);
      ppc_srwi(7, 6, SH2BLK_PAGE_SHIFT);
      ppc_lbzx(0, RPG, 7);
      ppc_cmpwi(0, 0);
      site2 = bc_fwd(BO_FALSE, BI_CR0_EQ);
      if (size == 1)
         ppc_stbx(vr, RHW, 6);
      else if (size == 2)
         ppc_sthx(vr, RHW, 6);
      else
         ppc_stwx(vr, RHW, 6);
   }
   else
      site = b_fwd();
   c = cold_new(COLD_WR, site);
   c->resume = J.P;
   c->size = size;
   c->ar = ar;
   c->vr = vr;
   c->pend = J.pend;
   c->dest = site2;   // the second branch into the same cold code
   c->deadchk = !J.in_slot && !J.is_last;
   cold_set_exit(c, J.idx + 1, pc_after, cyc_after, insn, 0);
}

// a load from an address known when the block is compiled (PC-relative)
static void emit_load_const(int size, u32 addr, int dest)
{
   if ((sh2ppc_opt & OPT_FASTMEM) && (addr & 0xCE000000) == 0x06000000)
   {
      const int d = xw(dest, 3);
      u32 off = addr & 0xFFFFF;
      int base = RHW;

      if (off > 0x7FFF)
      {
         ppc_addis(5, RHW, HA16(off));
         base = 5;
      }
      if (size == 2)
         ppc_lha(d, base, LO16(off));
      else
         ppc_lwz(d, base, LO16(off));
      xdone(dest, d);
   }
   else if ((sh2ppc_opt & OPT_LWRAM) && (sh2ppc_opt & OPT_STUBMEM) && (addr & 0xCFF00000) == 0x00200000)
   {
      const int d = xw(dest, 3);
      const u32 lwvar = wram_var_addr(1), off = addr & 0xFFFFF;

      ppc_lis(5, HA16(lwvar));
      ppc_lwz(5, 5, LO16(lwvar));
      if (off > 0x7FFF)
         ppc_addis(5, 5, HA16(off));
      if (size == 2)
         ppc_lha(d, 5, LO16(off));
      else
         ppc_lwz(d, 5, LO16(off));
      xdone(dest, d);
   }
   else
   {
      int p, skip;

      li32(4, addr);
      ppc_li(7, J.pend);
      jmp_abs(stub_rd[size], 1);
      p = J.P;                        // the two places the stub returns to, as in the cold path of emit_load
      load_tail(size, dest, 0);
      skip = b_fwd();
      while (J.P < p + RD_RET_WORDS)
         ppc_ori(0, 0, 0);
      load_tail(size, dest, 0);
      patch(skip, J.P);
   }
}

// address register for Rb + disp: Rb's own register when there is no displacement
static int addr_disp(int b, int disp)
{
   const int a = rr(b, 4);

   if (!disp)
      return a;
   ppc_addi(4, a, disp);
   return 4;
}

// Rn -= size for a store; returns the register that holds the new Rn (the address)
static int predec(int n, int size)
{
   const int a = rr(n, 4);

   if (pin_host[n])
   {
      ppc_addi(a, a, -size);
      return a;
   }
   ppc_addi(4, 4, -size);
   ST(4, n);
   return 4;
}

// the address in Rn for a load, then Rn += size; returns the register that holds the address
static int postinc(int n, int size)
{
   const int a = rr(n, 4);

   if (pin_host[n])
   {
      ppc_mr(4, a);
      ppc_addi(a, a, size);
   }
   else
   {
      ppc_addi(5, 4, size);
      ST(5, n);
   }
   return 4;
}

//////////////////////////////////////////////////////////////////////////////
// One instruction as PowerPC code. Returns the cycles the handler counts, 0 when this kind (or this use of
// it) is left to the handler; nothing has been emitted then. pc is what the handler finds in regs.PC: the
// address of the instruction, or the branch target for a delay slot (pc_known = 0: not known here).
// a, b: the host registers of the operands (rr), d: of the result (rw / rdone).

static int emit_native(int k, u32 insn, u32 pc, int pc_known)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, d4 = insn & 15, imm = insn & 0xFF;
   const u32 pc_after = pc + 2;
   int c = 1, size = 4, t, a, b, d, s, ar, vr;

   if (J.in_slot && (k == SH2K_movll || k == SH2K_movwl))
      return 0;
   switch (k)
   {
      case SH2K_nop:
         break;
      case SH2K_mov:
         a = rr(m, 3);
         rset(n, a);
         break;
      case SH2K_movi:
         d = rw(n, 3);
         ppc_li(d, (s8)imm);
         rdone(n, d);
         break;
      case SH2K_mova:
         if (!pc_known)
            return 0;
         d = rw(0, 3);
         li32(d, ((pc + 4) & 0xFFFFFFFC) + (imm << 2));
         rdone(0, d);
         break;
      case SH2K_add:
         a = rr(n, 3);
         b = rr(m, 4);
         d = rw(n, 3);
         ppc_add(d, a, b);
         rdone(n, d);
         break;
      case SH2K_addi:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_addi(d, a, (s8)imm);
         rdone(n, d);
         break;
      case SH2K_sub:
         a = rr(n, 3);
         b = rr(m, 4);
         d = rw(n, 3);
         ppc_subf(d, b, a);
         rdone(n, d);
         break;
      case SH2K_y_and:
         a = rr(n, 3);
         b = rr(m, 4);
         d = rw(n, 3);
         ppc_and(d, a, b);
         rdone(n, d);
         break;
      case SH2K_y_or:
         a = rr(n, 3);
         b = rr(m, 4);
         d = rw(n, 3);
         ppc_or(d, a, b);
         rdone(n, d);
         break;
      case SH2K_y_xor:
         a = rr(n, 3);
         b = rr(m, 4);
         d = rw(n, 3);
         ppc_xor(d, a, b);
         rdone(n, d);
         break;
      case SH2K_andi:
         a = rr(0, 3);
         d = rw(0, 3);
         ppc_andi(d, a, imm);
         rdone(0, d);
         break;
      case SH2K_ori:
         a = rr(0, 3);
         d = rw(0, 3);
         ppc_ori(d, a, imm);
         rdone(0, d);
         break;
      case SH2K_xori:
         a = rr(0, 3);
         d = rw(0, 3);
         ppc_xori(d, a, imm);
         rdone(0, d);
         break;
      case SH2K_y_not:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_nor(d, a, a);
         rdone(n, d);
         break;
      case SH2K_neg:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_neg(d, a);
         rdone(n, d);
         break;
      case SH2K_extsb:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_extsb(d, a);
         rdone(n, d);
         break;
      case SH2K_extsw:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_extsh(d, a);
         rdone(n, d);
         break;
      case SH2K_extub:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_rlwinm(d, a, 0, 24, 31);
         rdone(n, d);
         break;
      case SH2K_extuw:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_rlwinm(d, a, 0, 16, 31);
         rdone(n, d);
         break;
      case SH2K_swapb:
         a = rr(m, 4);
         ppc_rlwinm(3, a, 0, 0, 15);
         ppc_rlwimi(3, a, 8, 16, 23);
         ppc_rlwimi(3, a, 24, 24, 31);
         rset(n, 3);
         break;
      case SH2K_swapw:
         a = rr(m, 3);
         d = rw(n, 3);
         ppc_rotlwi(d, a, 16);
         rdone(n, d);
         break;
      case SH2K_xtrct:
         a = rr(n, 3);
         b = rr(m, 4);
         ppc_srwi(3, a, 16);
         ppc_rlwimi(3, b, 16, 0, 15);
         rset(n, 3);
         break;
      case SH2K_shll2:
      case SH2K_shll8:
      case SH2K_shll16:
         t = k == SH2K_shll2 ? 2 : k == SH2K_shll8 ? 8 : 16;
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_slwi(d, a, t);
         rdone(n, d);
         break;
      case SH2K_shlr2:
      case SH2K_shlr8:
      case SH2K_shlr16:
         t = k == SH2K_shlr2 ? 2 : k == SH2K_shlr8 ? 8 : 16;
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_srwi(d, a, t);
         rdone(n, d);
         break;
      case SH2K_shll:
      case SH2K_shal:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_srwi(0, a, 31);
         if (t_cr)
            t_eq(0, 1);
         ppc_slwi(d, a, 1);
         rdone(n, d);
         if (!t_cr)
            set_t(0);
         break;
      case SH2K_shlr:
      case SH2K_shar:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_rlwinm(0, a, 0, 31, 31);
         if (t_cr)
            t_eq(0, 1);
         if (k == SH2K_shlr)
            ppc_srwi(d, a, 1);
         else
            ppc_srawi(d, a, 1);
         rdone(n, d);
         if (!t_cr)
            set_t(0);
         break;
      case SH2K_rotl:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_rotlwi(d, a, 1);
         rdone(n, d);
         ppc_rlwinm(0, d, 0, 31, 31);
         if (t_cr)
            t_eq(0, 1);
         else
            set_t(0);
         break;
      case SH2K_rotr:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_rlwinm(0, a, 0, 31, 31);
         if (t_cr)
            t_eq(0, 1);
         ppc_rotlwi(d, a, 31);
         rdone(n, d);
         if (!t_cr)
            set_t(0);
         break;
      case SH2K_rotcl:
         a = rr(n, 3);
         d = rw(n, 3);
         if (t_cr)
         {
            ppc_mfcr(9);
            ppc_rlwinm(9, 9, TBIT + 1, 31, 31);
            ppc_srwi(0, a, 31);
            t_eq(0, 1);
            ppc_slwi(d, a, 1);
            ppc_or(d, d, 9);
            rdone(n, d);
            break;
         }
         s = xr(OFF_SR, 9);
         ppc_srwi(0, a, 31);
         ppc_slwi(d, a, 1);
         ppc_rlwimi(d, s, 0, 31, 31);
         rdone(n, d);
         ppc_rlwimi(s, 0, 0, 31, 31);
         xdone(OFF_SR, s);
         break;
      case SH2K_rotcr:
         a = rr(n, 3);
         d = rw(n, 3);
         if (t_cr)
         {
            ppc_mfcr(9);
            ppc_rlwinm(9, 9, TBIT + 1, 31, 31);
            ppc_rlwinm(0, a, 0, 31, 31);
            t_eq(0, 1);
            ppc_srwi(d, a, 1);
            ppc_rlwimi(d, 9, 31, 0, 0);
            rdone(n, d);
            break;
         }
         s = xr(OFF_SR, 9);
         ppc_rlwinm(0, a, 0, 31, 31);
         ppc_srwi(d, a, 1);
         ppc_rlwimi(d, s, 31, 0, 0);
         rdone(n, d);
         ppc_rlwimi(s, 0, 0, 31, 31);
         xdone(OFF_SR, s);
         break;
      case SH2K_dt:
         a = rr(n, 3);
         d = rw(n, 3);
         ppc_addi(d, a, -1);
         rdone(n, d);
         if (t_cr)
         {
            t_eq(d, 0);
            break;
         }
         ppc_cntlzw(0, d);
         ppc_srwi(0, 0, 5);
         set_t(0);
         break;
      case SH2K_cmpeq:
         a = rr(n, 3);
         b = rr(m, 4);
         if (t_cr)
         {
            ppc_cmp(2, a, b, 0);
            break;
         }
         ppc_xor(0, a, b);
         ppc_cntlzw(0, 0);
         ppc_srwi(0, 0, 5);
         set_t(0);
         break;
      case SH2K_cmpim:
         a = rr(0, 3);
         if (t_cr)
         {
            t_eq(a, (s32)(s8)imm);
            break;
         }
         ppc_addi(0, a, -(s32)(s8)imm);
         ppc_cntlzw(0, 0);
         ppc_srwi(0, 0, 5);
         set_t(0);
         break;
      case SH2K_cmpge:
      case SH2K_cmpgt:
      case SH2K_cmphs:
      case SH2K_cmphi:
         a = rr(n, 3);
         b = rr(m, 4);
         if (k == SH2K_cmpge || k == SH2K_cmpgt)
            ppc_cmpw(a, b);
         else
            ppc_cmplw(a, b);
         if (t_cr)
         {
            if (k == SH2K_cmpgt || k == SH2K_cmphi)
               CR_MOVE(TBIT, BI_CR0_GT);
            else
               CR_NOT(TBIT, BI_CR0_LT);
            break;
         }
         ppc_mfcr(0);
         if (k == SH2K_cmpgt || k == SH2K_cmphi)
            ppc_rlwinm(0, 0, 2, 31, 31);    // GT
         else
         {
            ppc_rlwinm(0, 0, 1, 31, 31);    // not LT
            ppc_xori(0, 0, 1);
         }
         set_t(0);
         break;
      case SH2K_cmppz:
         a = rr(n, 3);
         ppc_srwi(0, a, 31);
         if (t_cr)
         {
            t_eq(0, 0);
            break;
         }
         ppc_xori(0, 0, 1);
         set_t(0);
         break;
      case SH2K_cmppl:
         a = rr(n, 3);
         if (t_cr)
         {
            ppc_cmpwi(a, 0);
            CR_MOVE(TBIT, BI_CR0_GT);
            break;
         }
         ppc_neg(0, a);
         ppc_andc(0, 0, a);
         ppc_srwi(0, 0, 31);
         set_t(0);
         break;
      case SH2K_tst:
         a = rr(n, 3);
         b = rr(m, 4);
         ppc_and(0, a, b);
         if (t_cr)
         {
            t_eq(0, 0);
            break;
         }
         ppc_cntlzw(0, 0);
         ppc_srwi(0, 0, 5);
         set_t(0);
         break;
      case SH2K_tsti:
         a = rr(0, 3);
         ppc_andi(0, a, imm);
         if (t_cr)
         {
            t_eq(0, 0);
            break;
         }
         ppc_cntlzw(0, 0);
         ppc_srwi(0, 0, 5);
         set_t(0);
         break;
      case SH2K_sett:
         if (t_cr)
         {
            CR_SET(TBIT);
            break;
         }
         s = xr(OFF_SR, 9);
         ppc_ori(s, s, 1);
         xdone(OFF_SR, s);
         break;
      case SH2K_clrt:
         if (t_cr)
         {
            CR_CLR(TBIT);
            break;
         }
         s = xr(OFF_SR, 9);
         ppc_rlwinm(s, s, 0, 0, 30);
         xdone(OFF_SR, s);
         break;
      case SH2K_movt:
         if (t_cr)
         {
            d = rw(n, 3);
            ppc_mfcr(0);
            ppc_rlwinm(d, 0, TBIT + 1, 31, 31);
            rdone(n, d);
            break;
         }
         s = xr(OFF_SR, 9);
         d = rw(n, 3);
         ppc_rlwinm(d, s, 0, 31, 31);
         rdone(n, d);
         break;
      case SH2K_stcsr:   t = OFF_SR;   goto st_reg;
      case SH2K_stcgbr:  t = OFF_GBR;  goto st_reg;
      case SH2K_stcvbr:  t = OFF_VBR;  goto st_reg;
      case SH2K_stsmach: t = OFF_MACH; goto st_reg;
      case SH2K_stsmacl: t = OFF_MACL; goto st_reg;
      case SH2K_stspr:   t = OFF_PR;
      st_reg:
         a = xr(t, 3);
         rset(n, a);
         break;
      case SH2K_ldcgbr:  t = OFF_GBR;  goto ld_reg;
      case SH2K_ldcvbr:  t = OFF_VBR;  goto ld_reg;
      case SH2K_ldsmach: t = OFF_MACH; goto ld_reg;
      case SH2K_ldsmacl: t = OFF_MACL; goto ld_reg;
      case SH2K_ldspr:   t = OFF_PR;
      ld_reg:
         a = rr(n, 3);
         STX(a, t);
         break;
      case SH2K_clrmac:
         ppc_li(3, 0);
         STX(3, OFF_MACH);
         STX(3, OFF_MACL);
         break;
      case SH2K_mull:
         a = rr(n, 3);
         b = rr(m, 4);
         ppc_mullw(3, a, b);
         STX(3, OFF_MACL);
         c = 2;
         break;
      case SH2K_muls:
      case SH2K_mulu:
         a = rr(n, 3);
         b = rr(m, 4);
         if (k == SH2K_muls)
         {
            ppc_extsh(3, a);
            ppc_extsh(4, b);
         }
         else
         {
            ppc_rlwinm(3, a, 0, 16, 31);
            ppc_rlwinm(4, b, 0, 16, 31);
         }
         ppc_mullw(3, 3, 4);
         STX(3, OFF_MACL);
         break;
      case SH2K_dmulu:
      case SH2K_dmuls:
         a = rr(n, 3);
         b = rr(m, 4);
         if (k == SH2K_dmulu)
            ppc_mulhwux(5, a, b, 0);
         else
            ppc_mulhwx(5, a, b, 0);
         ppc_mullw(6, a, b);
         STX(5, OFF_MACH);
         STX(6, OFF_MACL);
         c = 2;
         break;

      // loads
      case SH2K_movbl:   size = 1;
      /* fall through */
      case SH2K_movwl:   if (k == SH2K_movwl) size = 2;
      /* fall through */
      case SH2K_movll:
         ar = rr(m, 4);
         emit_load(size, ar, n * 4, pc_after, J.pend + 1, insn);
         if (size != 1)
            J.cold[J.ncold - 1].fn = J.fn;   // on the CD block the handler runs, with its sh2_check_wait
         break;
      case SH2K_movbl0:  size = 1;
      /* fall through */
      case SH2K_movwl0:  if (k == SH2K_movwl0) size = 2;
      /* fall through */
      case SH2K_movll0:
         a = rr(m, 4);
         b = rr(0, 5);
         ppc_add(4, a, b);
         emit_load(size, 4, n * 4, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbl4:
         emit_load(1, addr_disp(m, d4), 0, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movwl4:
         emit_load(2, addr_disp(m, d4 * 2), 0, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movll4:
         emit_load(4, addr_disp(m, d4 * 4), n * 4, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movblg:  size = 1;
      /* fall through */
      case SH2K_movwlg:  if (k == SH2K_movwlg) size = 2;
      /* fall through */
      case SH2K_movllg:
         LDX(4, OFF_GBR);
         if (imm)
            ppc_addi(4, 4, imm * size);
         emit_load(size, 4, 0, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbp:   size = 1;
      /* fall through */
      case SH2K_movwp:   if (k == SH2K_movwp) size = 2;
      /* fall through */
      case SH2K_movlp:
         ar = n != m ? postinc(m, size) : rr(m, 4);
         emit_load(size, ar, n * 4, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movli:
         if (!pc_known)
            return 0;
         emit_load_const(4, ((pc + 4) & 0xFFFFFFFC) + (imm << 2), n * 4);
         break;
      case SH2K_movwi:
         if (!pc_known)
            return 0;
         emit_load_const(2, pc + (imm << 1) + 4, n * 4);
         break;
      case SH2K_ldsmpr:   t = OFF_PR;   goto ld_pop;
      case SH2K_ldsmmach: t = OFF_MACH; goto ld_pop;
      case SH2K_ldsmmacl: t = OFF_MACL; goto ld_pop;
      case SH2K_ldcmgbr:  t = OFF_GBR; c = 3; goto ld_pop;
      case SH2K_ldcmvbr:  t = OFF_VBR; c = 3;
      ld_pop:
         ar = postinc(n, 4);
         emit_load(4, ar, t, pc_after, J.pend + c, insn);
         break;

      // stores
      case SH2K_movbs:   size = 1;
      /* fall through */
      case SH2K_movws:   if (k == SH2K_movws) size = 2;
      /* fall through */
      case SH2K_movls:
         ar = rr(n, 4);
         vr = rr(m, 5);
         emit_store(size, ar, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbs0:  size = 1;
      /* fall through */
      case SH2K_movws0:  if (k == SH2K_movws0) size = 2;
      /* fall through */
      case SH2K_movls0:
         a = rr(n, 4);
         b = rr(0, 5);
         ppc_add(4, a, b);
         vr = rr(m, 5);
         emit_store(size, 4, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbs4:
         ar = addr_disp(m, d4);
         vr = rr(0, 5);
         emit_store(1, ar, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movws4:
         ar = addr_disp(m, d4 * 2);
         vr = rr(0, 5);
         emit_store(2, ar, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movls4:
         ar = addr_disp(n, d4 * 4);
         vr = rr(m, 5);
         emit_store(4, ar, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbsg:  size = 1;
      /* fall through */
      case SH2K_movwsg:  if (k == SH2K_movwsg) size = 2;
      /* fall through */
      case SH2K_movlsg:
         LDX(4, OFF_GBR);
         if (imm)
            ppc_addi(4, 4, imm * size);
         vr = rr(0, 5);
         emit_store(size, 4, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_movbm:   size = 1;
      /* fall through */
      case SH2K_movwm:   if (k == SH2K_movwm) size = 2;
      /* fall through */
      case SH2K_movlm:
         // the value is read before Rn changes (Rm may be Rn); nothing the store calls looks at Rn
         if (m == n && pin_host[n])
         {
            ppc_mr(5, pin_host[n]);
            vr = 5;
         }
         else
            vr = rr(m, 5);
         ar = predec(n, size);
         emit_store(size, ar, vr, pc_after, J.pend + 1, insn);
         break;
      case SH2K_stsmpr:   t = OFF_PR;   goto st_push;
      case SH2K_stsmmach: t = OFF_MACH; goto st_push;
      case SH2K_stsmmacl: t = OFF_MACL; goto st_push;
      case SH2K_stcmgbr:  t = OFF_GBR; c = 2; goto st_push;
      case SH2K_stcmsr:   t = OFF_SR;  c = 2; goto st_push;
      case SH2K_stcmvbr:  t = OFF_VBR; c = 2;
      st_push:
         vr = xr(t, 5);
         ar = predec(n, 4);
         emit_store(4, ar, vr, pc_after, J.pend + c, insn);
         break;

      default:
         return 0;
   }
   return c;
}

// kinds emit_native takes whatever the operands (keep in step with the switch above); used to decide before
// anything is emitted
static int native_kind(int k)
{
   switch (k)
   {
      case SH2K_nop: case SH2K_mov: case SH2K_movi: case SH2K_mova: case SH2K_add: case SH2K_addi: case SH2K_sub:
      case SH2K_y_and: case SH2K_y_or: case SH2K_y_xor: case SH2K_andi: case SH2K_ori: case SH2K_xori:
      case SH2K_y_not: case SH2K_neg: case SH2K_extsb: case SH2K_extsw: case SH2K_extub: case SH2K_extuw:
      case SH2K_swapb: case SH2K_swapw: case SH2K_xtrct: case SH2K_shll2: case SH2K_shll8: case SH2K_shll16:
      case SH2K_shlr2: case SH2K_shlr8: case SH2K_shlr16: case SH2K_shll: case SH2K_shal: case SH2K_shlr:
      case SH2K_shar: case SH2K_rotl: case SH2K_rotr: case SH2K_rotcl: case SH2K_rotcr: case SH2K_dt:
      case SH2K_cmpeq: case SH2K_cmpim: case SH2K_cmpge: case SH2K_cmpgt: case SH2K_cmphs: case SH2K_cmphi:
      case SH2K_cmppz: case SH2K_cmppl: case SH2K_tst: case SH2K_tsti: case SH2K_sett: case SH2K_clrt:
      case SH2K_movt: case SH2K_stcsr: case SH2K_stcgbr: case SH2K_stcvbr: case SH2K_stsmach: case SH2K_stsmacl:
      case SH2K_stspr: case SH2K_ldcgbr: case SH2K_ldcvbr: case SH2K_ldsmach: case SH2K_ldsmacl: case SH2K_ldspr:
      case SH2K_clrmac: case SH2K_mull: case SH2K_muls: case SH2K_mulu: case SH2K_dmulu: case SH2K_dmuls:
      case SH2K_movbl: case SH2K_movwl: case SH2K_movll: case SH2K_movbl0: case SH2K_movwl0: case SH2K_movll0:
      case SH2K_movbl4: case SH2K_movwl4: case SH2K_movll4: case SH2K_movblg: case SH2K_movwlg: case SH2K_movllg:
      case SH2K_movbp: case SH2K_movwp: case SH2K_movlp: case SH2K_movli: case SH2K_movwi: case SH2K_ldsmpr:
      case SH2K_ldsmmach: case SH2K_ldsmmacl: case SH2K_ldcmgbr: case SH2K_ldcmvbr: case SH2K_movbs:
      case SH2K_movws: case SH2K_movls: case SH2K_movbs0: case SH2K_movws0: case SH2K_movls0: case SH2K_movbs4:
      case SH2K_movws4: case SH2K_movls4: case SH2K_movbsg: case SH2K_movwsg: case SH2K_movlsg: case SH2K_movbm:
      case SH2K_movwm: case SH2K_movlm: case SH2K_stsmpr: case SH2K_stsmmach: case SH2K_stsmmacl:
      case SH2K_stcmgbr: case SH2K_stcmsr: case SH2K_stcmvbr:
         return 1;
   }
   return 0;
}

// handlers that touch nothing but registers and always step PC by 2: no tests are needed after a call
static int pure_kind(int k)
{
   switch (k)
   {
      case SH2K_addc: case SH2K_addv: case SH2K_cmpstr: case SH2K_div0s: case SH2K_div0u: case SH2K_div1:
      case SH2K_negc: case SH2K_subc: case SH2K_subv:
         return 1;
      case SH2K_movbl: case SH2K_movwl: case SH2K_movll: case SH2K_movbl0: case SH2K_movwl0: case SH2K_movll0:
      case SH2K_movbl4: case SH2K_movwl4: case SH2K_movll4: case SH2K_movblg: case SH2K_movwlg: case SH2K_movllg:
      case SH2K_movbp: case SH2K_movwp: case SH2K_movlp: case SH2K_movli: case SH2K_movwi: case SH2K_ldsmpr:
      case SH2K_ldsmmach: case SH2K_ldsmmacl: case SH2K_ldcmgbr: case SH2K_ldcmvbr: case SH2K_movbs:
      case SH2K_movws: case SH2K_movls: case SH2K_movbs0: case SH2K_movws0: case SH2K_movls0: case SH2K_movbs4:
      case SH2K_movws4: case SH2K_movls4: case SH2K_movbsg: case SH2K_movwsg: case SH2K_movlsg: case SH2K_movbm:
      case SH2K_movwm: case SH2K_movlm: case SH2K_stsmpr: case SH2K_stsmmach: case SH2K_stsmmacl:
      case SH2K_stcmgbr: case SH2K_stcmsr: case SH2K_stcmvbr:
         return 0;
   }
   return native_kind(k);
}

static int native_on(int k)
{
   return k != SH2K_none && k <= sh2ppc_native_max;
}

//////////////////////////////////////////////////////////////////////////////

// call the handler of an instruction that is not a delay slot. Afterwards everything is in memory.
static void emit_handler(sh2blk_fn fn, u32 insn, u32 pc, int k)
{
   flush_cycles();
   if (!J.pc_mem)
   {
      li32(4, pc);
      STX(4, OFF_PC);
   }
   set_insn(insn);
   call_handler((void *)fn);
   J.insn_mem = 1;
   J.pc_mem = 1;
   if (J.is_last)
   {
      exit_plain(0);
      return;
   }
   if (!pure_kind(k))
   {
      cold_rec *c;

      // the block goes on only if the handler stepped to the next instruction (a stalled mov.l does not)...
      LDX(0, OFF_PC);
      ppc_xoris(0, 0, (pc + 2) >> 16);
      ppc_cmplwi(0, (pc + 2) & 0xFFFF);
      c = cold_new(COLD_EXIT, bc_fwd(BO_FALSE, BI_CR0_EQ));
      cold_set_exit(c, 0, 0, 0, 0, 1);
      // ...and did not discard this block
      dead_test();
      c = cold_new(COLD_EXIT, bc_fwd(BO_FALSE, BI_CR0_EQ));
      cold_set_exit(c, J.idx + 1, 0, 0, 0, 1);
   }
}

// can the delay slot instruction be emitted natively, given whether the branch target is known here?
static int slot_native(u32 dslot, int pc_known)
{
   const int k = sh2ppc_kind[dslot];

   if (!(sh2ppc_opt & OPT_SLOT) || !native_on(k) || !native_kind(k) || (sh2blk_flags[dslot] & SH2BLK_END))
      return 0;
   if (k == SH2K_movll || k == SH2K_movwl)
      return 0;   // their slow path is the handler, which SH2delay wraps differently
   if (!pc_known && (k == SH2K_mova || k == SH2K_movli || k == SH2K_movwi))
      return 0;
   return 1;
}

// The delay slot and the end of the block. The branch has set PR and added its cycles to J.pend; the target
// is tgt (pc_known) or already in regs.PC. Returns 1 when the slot was native.
static int emit_slot_exit(SH2_struct *sh, u32 dslot, int pc_known, u32 tgt)
{
   if (slot_native(dslot, pc_known))
   {
      J.in_slot = 1;
      J.pend += emit_native(sh2ppc_kind[dslot], dslot, tgt, pc_known);
      J.in_slot = 0;
      if (pc_known)
         exit_full(0, tgt, J.pend, dslot);
      else
         exit_cyc(0, J.pend, dslot);
      return 1;
   }
   // as SH2delay: the slot's handler runs with the target in PC and steps it; step it back
   if (pc_known)
   {
      li32(4, tgt);
      STX(4, OFF_PC);
   }
   flush_cycles();
   set_insn(dslot);
   call_handler(sh->opcodes[dslot]);
   LDX(3, OFF_PC);
   ppc_addi(3, 3, -2);
   STX(3, OFF_PC);
   jmp_abs(stub_dispatch, 0);
   return 0;
}

static int branch_kind(int k)
{
   switch (k)
   {
      case SH2K_bf: case SH2K_bt: case SH2K_bfs: case SH2K_bts: case SH2K_bra: case SH2K_bsr: case SH2K_braf:
      case SH2K_bsrf: case SH2K_jmp: case SH2K_jsr: case SH2K_rts:
         return 1;
   }
   return 0;
}

// a branch that ends the block, natively. Returns the number of native instructions (1, or 2 with the slot).
static int emit_branch(SH2_struct *sh, int k, u32 insn, u32 pc, u32 dslot)
{
   const int n = (insn >> 8) & 15;
   const s32 d8 = (s32)(s8)insn;
   s32 d12 = insn & 0xFFF;
   const int pend0 = J.pend;
   int site, r;

   if (d12 & 0x800)
      d12 |= 0xFFFFF000;
   switch (k)
   {
      case SH2K_bf:
      case SH2K_bt:
         if (t_cr)
            site = bc_fwd(k == SH2K_bt ? BO_FALSE : BO_TRUE, TBIT);
         else
         {
            r = xr(OFF_SR, 9);
            ppc_andi(0, r, 1);
            site = bc_fwd(k == SH2K_bt ? BO_TRUE : BO_FALSE, BI_CR0_EQ);   // to "not taken"
         }
         exit_full(0, pc + (d8 << 1) + 4, pend0 + 3, insn);
         patch(site, J.P);
         exit_full(0, pc + 2, pend0 + 1, insn);
         return 1;
      case SH2K_bfs:
      case SH2K_bts:
         if (t_cr)
            site = bc_fwd(k == SH2K_bts ? BO_FALSE : BO_TRUE, TBIT);
         else
         {
            r = xr(OFF_SR, 9);
            ppc_andi(0, r, 1);
            site = bc_fwd(k == SH2K_bts ? BO_TRUE : BO_FALSE, BI_CR0_EQ);
         }
         J.pend = pend0 + 2;
         r = emit_slot_exit(sh, dslot, 1, pc + (d8 << 1) + 4);
         patch(site, J.P);
         exit_full(0, pc + 2, pend0 + 1, insn);
         return 1 + r;
      case SH2K_bsr:
         li32(3, pc + 4);
         STX(3, OFF_PR);
      /* fall through */
      case SH2K_bra:
         J.pend += 2;
         return 1 + emit_slot_exit(sh, dslot, 1, pc + (d12 << 1) + 4);
      case SH2K_bsrf:
      case SH2K_braf:
         li32(4, pc + 4);
         if (k == SH2K_bsrf)
            STX(4, OFF_PR);
         r = rr(n, 3);
         ppc_add(3, r, 4);
         STX(3, OFF_PC);
         break;
      case SH2K_jsr:
         li32(4, pc + 4);
         STX(4, OFF_PR);
      /* fall through */
      case SH2K_jmp:
         r = rr(n, 3);
         STX(r, OFF_PC);
         break;
      case SH2K_rts:
         LDX(3, OFF_PR);
         STX(3, OFF_PC);
         break;
   }
   J.pend += 2;
   return 1 + emit_slot_exit(sh, dslot, 0, 0);
}

//////////////////////////////////////////////////////////////////////////////

// the handler of the instruction at pc (cyc cycles pending before it) in place of its native code
static void cold_handler(const cold_rec *c, u32 pc, int cyc)
{
   int s1, s2;

   if (cyc)
      ppc_addi(RCYC, RCYC, cyc);
   li32(4, pc);
   STX(4, OFF_PC);
   set_insn(c->insn);
   call_handler((void *)c->fn);
   // stalled (PC not stepped): the block ends here, everything is in memory
   LDX(0, OFF_PC);
   ppc_xoris(0, 0, (pc + 2) >> 16);
   ppc_cmplwi(0, (pc + 2) & 0xFFFF);
   s1 = bc_fwd(BO_FALSE, BI_CR0_EQ);
   s2 = -1;
   if (c->deadchk)
   {
      dead_test();
      s2 = bc_fwd(BO_FALSE, BI_CR0_EQ);
   }
   // back to the straight path, which still has the cycles up to and with this instruction pending
   ppc_addi(RCYC, RCYC, -(cyc + 1));
   b_to(c->resume);
   patch(s1, J.P);
   exit_plain(0);
   if (s2 >= 0)
   {
      patch(s2, J.P);
      exit_plain(c->k);
   }
}

static void emit_cold(const cold_rec *c)
{
   int s1, p;
   u32 arena_size;

   patch(c->site, J.P);
   switch (c->type)
   {
      case COLD_EXIT:
         if (c->plain)
            exit_plain(c->k);
         else
            exit_full(c->k, c->pc, c->cyc, c->insn);
         break;
      case COLD_LINK:
         patch(c->site2, J.P);
         li32(3, c->k < 0 ? SH2PPC_RET_LOOKUP :
                 SH2PPC_RET_LINK | (u32)((u8 *)&J.b->link[c->k] - sh2blk_arena_base(&arena_size)));
         li32(4, c->pc);
         ppc_li(6, (s16)c->insn);
         jmp_abs(stub_exit_pc0, 0);
         break;
      case COLD_RD:
         s1 = -1;
         if (c->fn)
         {
            // mov.l / mov.w @Rm,Rn on the CD block (sh2_check_wait): the handler
            ppc_rlwinm(0, c->ar, 12, 24, 31);
            ppc_cmplwi(0, 0x58);
            s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);
         }
         if (c->size == 1 && (sh2ppc_opt & OPT_STUBMEM))
         {
            // the free-running timer's status register, which the slave CPU polls: OnchipReadByte(0x11)
            const int d = xw(c->dest, 3);
            int s2;

            ppc_xoris(0, c->ar, 0xFFFF);
            ppc_cmplwi(0, 0xFE11);
            s2 = bc_fwd(BO_FALSE, BI_CR0_EQ);
            ppc_lbz(d, RREG, OFF_FTCSR);
            ppc_extsb(d, d);
            xdone(c->dest, d);
            b_to(c->resume);
            patch(s2, J.P);
         }
         if (c->ar != 4)
            ppc_mr(4, c->ar);
         ppc_li(7, c->pend);
         jmp_abs(stub_rd[c->size], 1);
         // the stub returns here when it did the load itself: no C ran, nothing can have happened to the block
         p = J.P;
         load_tail(c->size, c->dest, 0);
         b_to(c->resume);
         while (J.P < p + RD_RET_WORDS)
            ppc_ori(0, 0, 0);
         // and here (RD_RET_WORDS on) after a C function
         load_tail(c->size, c->dest, 0);
         if (c->deadchk)
         {
            dead_test();
            bc_to(BO_TRUE, BI_CR0_EQ, c->resume);
            exit_full(c->k, c->pc, c->cyc, c->insn);
         }
         else
            b_to(c->resume);
         if (s1 >= 0)
         {
            patch(s1, J.P);
            cold_handler(c, c->pc - 2, c->pend);
         }
         break;
      case COLD_WR:
         if (c->dest >= 0)
            patch(c->dest, J.P);
         if (c->ar != 4)
            ppc_mr(4, c->ar);
         if (c->vr != 5)
            ppc_mr(5, c->vr);
         ppc_li(7, c->pend);
         jmp_abs(stub_wr[c->size], 1);
         b_to(c->resume);            // the stub did the store itself
         if (c->deadchk)             // one word on: a C function did
         {
            dead_test();
            bc_to(BO_TRUE, BI_CR0_EQ, c->resume);
            exit_full(c->k, c->pc, c->cyc, c->insn);
         }
         else
            b_to(c->resume);
         break;
   }
}

//////////////////////////////////////////////////////////////////////////////

static void pin_store_all(void)
{
   int n;

   for (n = 0; n < 16; n++)
      if (pin_host[n])
         ST(pin_host[n], n);
   if (pin_sr)
   {
      if (t_cr)
         t_to_sr();
      STX(pin_sr, OFF_SR);
   }
}

static void pin_load_all(void)
{
   int n;

   for (n = 0; n < 16; n++)
      if (pin_host[n])
         LD(pin_host[n], n);
   if (pin_sr)
   {
      LDX(pin_sr, OFF_SR);
      if (t_cr)
      {
         ppc_rlwinm(0, pin_sr, 0, 31, 31);
         t_eq(0, 1);
      }
   }
}

// host registers the entry stub saves: the fixed ones and those that hold guest registers
static int saved_reg(int r)
{
   int n;

   if (r >= RBUD || (pin_sr && r == pin_sr))
      return 1;
   for (n = 0; n < 16; n++)
      if (pin_host[n] == r)
         return 1;
   return 0;
}

//////////////////////////////////////////////////////////////////////////////

static void build_stubs(void)
{
   static const int rd_off[5] = { 0, (int)offsetof(SH2_struct, MappedMemoryReadByte),
                                  (int)offsetof(SH2_struct, MappedMemoryReadWord), 0,
                                  (int)offsetof(SH2_struct, MappedMemoryReadLong) };
   static const int wr_off[5] = { 0, (int)offsetof(SH2_struct, MappedMemoryWriteByte),
                                  (int)offsetof(SH2_struct, MappedMemoryWriteWord), 0,
                                  (int)offsetof(SH2_struct, MappedMemoryWriteLong) };
   const u32 hwvar = wram_var_addr(0), lwvar = wram_var_addr(1);
   int size, i, site, site2, site3;

   pin_setup();
   J.P = 0;
   J.org = 0;
   J.overflow = 0;

   // u32 run(SH2_struct *sh, void *code, u32 budget): called from C
   stub_run = here();
   ppc_stwu(1, 1, -FRAME);
   ppc_mflr(0);
   ppc_stw(0, 1, FRAME_LR);
   for (i = 14; i <= 31; i++)
      if (saved_reg(i))
         ppc_stw(i, 1, FRAME_SAVE(i));
   ppc_mr(RCTX, 3);
   lea(RREG, RCTX, (u32)offsetof(SH2_struct, regs));
   ppc_lis(RHW, HA16(hwvar));
   ppc_lwz(RHW, RHW, LO16(hwvar));
   li32(RPG, A(&sh2blk_pages[0][0]));
   ppc_mr(RBUD, 5);
   LDX(RCYC, OFF_CYC);
   if (t_cr)
   {
      // cr2 belongs to the caller
      ppc_mfcr(0);
      ppc_stw(0, 1, FRAME_CR);
   }
   pin_load_all();
   ppc_mtctr(4);
   ppc_bctr();

   // the ways back to C; r3 is the return value
   stub_exit_cyc = here();         // PC is in memory; r5 cycles to add, r6 the last instruction
   ppc_add(RCYC, RCYC, 5);
   site = b_fwd();
   stub_exit_pc = here();          // r4 PC, r5 cycles to add, r6 the last instruction
   ppc_add(RCYC, RCYC, 5);
   stub_exit_pc0 = here();         // r4 PC, r6 the last instruction
   STX(4, OFF_PC);
   patch(site, J.P);
   ppc_sth(6, RREG, OFF_INSN);
   stub_exit = here();             // PC and the instruction are in memory
   STX(RCYC, OFF_CYC);
   pin_store_all();
   if (t_cr)
   {
      ppc_lwz(0, 1, FRAME_CR);
      ppc_emit(0x7C000120u | (0x20u << 12));   // mtcrf 0x20,r0: cr2
   }
   ppc_lwz(0, 1, FRAME_LR);
   for (i = 14; i <= 31; i++)
      if (saved_reg(i))
         ppc_lwz(i, 1, FRAME_SAVE(i));
   ppc_mtlr(0);
   ppc_addi(1, 1, FRAME);
   ppc_blr();

   // the end of a block whose next PC is in r3 (and in regs.PC; the instruction is in memory): the budget
   // test of sh2blk.c, then the block from the indirect-branch cache
   stub_dispatch = here();
   ppc_cmplw(RCYC, RBUD);
   site = bc_fwd(BO_FALSE, BI_CR0_LT);
   ppc_lis(5, jc_addr() >> 16);
   ppc_rlwimi(5, 3, 2, 16, 28);
   ppc_lwz(6, 5, 0);
   ppc_lwz(7, 5, 4);
   ppc_cmplw(6, 3);
   site2 = bc_fwd(BO_FALSE, BI_CR0_EQ);
   ppc_mtctr(7);
   ppc_bctr();
   patch(site2, J.P);
   stub_miss = here();
   li32(3, SH2PPC_RET_LOOKUP);
   jmp_abs(stub_exit, 0);
   patch(site, J.P);
   ppc_li(3, 0);
   jmp_abs(stub_exit, 0);

   // call the handler in r12: the context gets the cycle count and the guest registers, and they are read back
   stub_callh = here();
   ppc_mflr(0);
   ppc_stw(0, 1, FRAME_T0);
   STX(RCYC, OFF_CYC);
   pin_store_all();
   ppc_mr(3, RCTX);
   ppc_mtctr(12);
   ppc_bctrl();
   LDX(RCYC, OFF_CYC);
   pin_load_all();
   ppc_lwz(0, 1, FRAME_T0);
   ppc_mtlr(0);
   ppc_blr();

   // loads outside High Work RAM: r4 address, r7 the cycles of the block's instructions before this one; r3
   // the value as the C function returns it. The C function finds the cycle count its handler would have.
   // It gets the guest registers as they are in the context: no memory read function looks at them (the
   // error report of YabSetError apart).
   for (size = 1; size <= 4; size <<= 1)
   {
      stub_rd[size] = here();
      site = -1;
      if (sh2ppc_opt & OPT_LWRAM)
      {
         ppc_rlwinm(0, 4, 12, 20, 31);
         ppc_andi(0, 0, 0xCFF);
         ppc_cmplwi(0, 0x002);
         site = bc_fwd(BO_FALSE, BI_CR0_EQ);
         ppc_lis(5, HA16(lwvar));
         ppc_lwz(5, 5, LO16(lwvar));
         ppc_rlwinm(6, 4, 0, 12, 31);
         if (size == 1)
            ppc_lbzx(3, 5, 6);
         else if (size == 2)
            ppc_lhzx(3, 5, 6);
         else
            ppc_lwzx(3, 5, 6);
         ppc_blr();
         patch(site, J.P);
      }
      if (sh2ppc_opt & OPT_STUBMEM)
      {
         // the data array (0x8....... and 0xC.......): DataArrayRead..., plain memory while the cache
         // emulation is off, and generated code only runs then
         ppc_rlwinm(0, 4, 3, 29, 31);
         ppc_ori(0, 0, 2);
         ppc_cmplwi(0, 6);
         site = bc_fwd(BO_FALSE, BI_CR0_EQ);
         ppc_rlwinm(6, 4, 0, 20, 31);
         lea(5, RREG, (u32)OFF_DATA);
         if (size == 1)
            ppc_lbzx(3, 5, 6);
         else if (size == 2)
            ppc_lhzx(3, 5, 6);
         else
            ppc_lwzx(3, 5, 6);
         ppc_blr();
         patch(site, J.P);
      }
      ppc_mflr(0);
      ppc_stw(0, 1, FRAME_T0);
      ppc_stw(7, 1, FRAME_T1);
      ppc_add(0, RCYC, 7);
      STX(0, OFF_CYC);
      ppc_mr(3, RCTX);
      ppc_addis(12, RCTX, HA16(rd_off[size]));
      ppc_lwz(12, 12, LO16(rd_off[size]));
      ppc_mtctr(12);
      ppc_bctrl();
      LDX(RCYC, OFF_CYC);
      ppc_lwz(7, 1, FRAME_T1);
      ppc_lwz(6, 1, FRAME_T0);
      ppc_subf(RCYC, 7, RCYC);
      ppc_addi(6, 6, RD_RET_WORDS * 4);
      ppc_mtlr(6);
      ppc_blr();
   }

   // stores outside High Work RAM or onto a page with blocks: r4 address, r5 value, r7 as for loads. A store
   // can do anything (start or reset a CPU): the context gets the guest registers and they are read back.
   for (size = 1; size <= 4; size <<= 1)
   {
      stub_wr[size] = here();
      site = site2 = site3 = -1;
      if (sh2ppc_opt & OPT_LWRAM)
      {
         ppc_rlwinm(0, 4, 12, 20, 31);
         ppc_andi(0, 0, 0xCFF);
         ppc_cmplwi(0, 0x002);
         site = bc_fwd(BO_FALSE, BI_CR0_EQ);
         if (size > 1)
         {
            ppc_andi(0, 4, size - 1);
            site2 = bc_fwd(BO_FALSE, BI_CR0_EQ);
         }
         ppc_rlwinm(6, 4, 0, 12, 31);
         ppc_srwi(8, 6, SH2BLK_PAGE_SHIFT);
         ppc_addi(8, 8, SH2BLK_PAGES + 1);   // sh2blk_pages[1]
         ppc_lbzx(0, RPG, 8);
         ppc_cmpwi(0, 0);
         site3 = bc_fwd(BO_FALSE, BI_CR0_EQ);
         ppc_lis(8, HA16(lwvar));
         ppc_lwz(8, 8, LO16(lwvar));
         if (size == 1)
            ppc_stbx(5, 8, 6);
         else if (size == 2)
            ppc_sthx(5, 8, 6);
         else
            ppc_stwx(5, 8, 6);
         ppc_blr();
         patch(site, J.P);
         if (site2 >= 0)
            patch(site2, J.P);
         patch(site3, J.P);
      }
      if (sh2ppc_opt & OPT_STUBMEM)
      {
         // the data array: DataArrayWrite...
         ppc_rlwinm(0, 4, 3, 29, 31);
         ppc_ori(0, 0, 2);
         ppc_cmplwi(0, 6);
         site = bc_fwd(BO_FALSE, BI_CR0_EQ);
         ppc_rlwinm(6, 4, 0, 20, 31);
         lea(8, RREG, (u32)OFF_DATA);
         if (size == 1)
            ppc_stbx(5, 8, 6);
         else if (size == 2)
            ppc_sthx(5, 8, 6);
         else
            ppc_stwx(5, 8, 6);
         ppc_blr();
         patch(site, J.P);
      }
      if (size == 1)
         ppc_rlwinm(5, 5, 0, 24, 31);
      else if (size == 2)
         ppc_rlwinm(5, 5, 0, 16, 31);
      ppc_mflr(0);
      ppc_stw(0, 1, FRAME_T0);
      ppc_stw(7, 1, FRAME_T1);
      ppc_add(0, RCYC, 7);
      STX(0, OFF_CYC);
      pin_store_all();
      ppc_mr(3, RCTX);
      ppc_addis(12, RCTX, HA16(wr_off[size]));
      ppc_lwz(12, 12, LO16(wr_off[size]));
      ppc_mtctr(12);
      ppc_bctrl();
      LDX(RCYC, OFF_CYC);
      pin_load_all();
      ppc_lwz(7, 1, FRAME_T1);
      ppc_lwz(6, 1, FRAME_T0);
      ppc_subf(RCYC, 7, RCYC);
      ppc_addi(6, 6, 4);
      ppc_mtlr(6);
      ppc_blr();
   }

   if (J.P > STUB_WORDS || J.overflow)
   {
      printf("[sh2ppc] stubs do not fit (%d words)\n", J.P);
      cc_state = -1;
      return;
   }
   cc_commit(0, J.buf, J.P);
#ifdef SH2PPC_SIM
   {
      const u32 start[SIM_STUBS] = { stub_run, stub_exit_cyc, stub_dispatch, stub_callh, stub_rd[1], stub_rd[2],
                                     stub_rd[4], stub_wr[1], stub_wr[2], stub_wr[4], cc_base + STUB_WORDS * 4 };
      memcpy(sh2ppc_sim_stub_start, start, sizeof(start));
   }
#endif
   stub_opt = sh2ppc_opt;
   stub_pin = sh2ppc_pin;
}

//////////////////////////////////////////////////////////////////////////////

static void jc_clear(void)
{
   int i;

   for (i = 0; i < JC_N; i++)
   {
      jc[i * 2] = 0xFFFFFFFF;
      jc[i * 2 + 1] = stub_miss;
   }
}

//////////////////////////////////////////////////////////////////////////////

void sh2ppc_set_host(const sh2ppc_host_ops *ops)
{
#ifdef BACKEND_WIIU
   host_ops = ops;
#else
   (void)ops;   // generated code runs in the simulator, in plain memory
#endif
}

int sh2ppc_ready(void)
{
   if (cc_state == 0)
   {
      jc = (u32 *)(((uintptr_t)jc_mem + JC_N * 8 - 1) & ~(uintptr_t)(JC_N * 8 - 1));
      cc_state = cc_alloc() == 0 ? 1 : -1;
      if (cc_state == 1 && (OFF_CYC > 0x7FF0 || OFF_CYC < 0 || OFF_INSN > 0x7FF0 || OFF_INSN < 0))
      {
         printf("[sh2ppc] the cycle count is out of reach of the register base\n");
         cc_state = -1;
      }
      if (cc_state == 1)
      {
         cc_used = BLOCKS0;
         build_stubs();
      }
      if (cc_state == 1)
         jc_clear();
   }
   return cc_state == 1;
}

//////////////////////////////////////////////////////////////////////////////

void sh2ppc_reset(void)
{
   if (cc_state != 1)
      return;
#ifdef SH2PPC_SIM
   memset(sh2ppc_sim_entry, 0, cc_used * sizeof(u32));
#endif
   cc_used = BLOCKS0;
   // never under running code: it is in the stubs
   if ((stub_opt != sh2ppc_opt || stub_pin != sh2ppc_pin) && !running)
      build_stubs();
   jc_clear();
}

//////////////////////////////////////////////////////////////////////////////

int sh2ppc_compile(SH2_struct *sh, sh2blk *b)
{
   int i, ended = 0, n_native = 0, n_all = b->n, nwords = 0;

   if (cc_state != 1)
      return -1;
#ifdef SH2PPC_SIM
   sim_sync();
#endif
   J.P = 0;
   J.org = cc_used;
   J.overflow = 0;
   J.pend = 0;
   J.pc_mem = 0;      // a block is entered from other blocks: regs.PC and "instruction" are not kept up
   J.insn_mem = 0;
   J.in_slot = 0;
   J.ncold = 0;
   J.dead_addr = A(&b->dead);
   J.b = b;
   J.nlink = 0;

   for (i = 0; i < b->n && !ended; i++)
   {
      const u32 insn = b->op[i].insn, pc = b->op[i].pc;
      const int k = sh2ppc_kind[insn];
      const int p0 = J.P;
      int done = 0;

      J.idx = i;
      J.fn = b->op[i].fn;
      J.is_last = i == b->n - 1;
      if (sh2blk_flags[insn] & SH2BLK_END)
      {
         if (sh2blk_flags[insn] & SH2BLK_DELAY)
            n_all++;
         if ((sh2ppc_opt & OPT_BRANCH) && native_on(k) && branch_kind(k))
         {
            n_native += emit_branch(sh, k, insn, pc, b->dslot);
            nwords += J.P - p0;
            done = 1;
         }
         ended = 1;
      }
      else if (native_on(k) && native_kind(k))
      {
         int c = emit_native(k, insn, pc, 1);
         if (c)
         {
            J.pend += c;
            J.pc_mem = 0;
            J.insn_mem = 0;
            n_native++;
            nwords += J.P - p0;
            done = 1;
         }
      }
      if (!done)
         emit_handler(b->op[i].fn, insn, pc, k);   // the last instruction: leaves the block
      if (sh2_block == 5 && i == 0 && b->n > 1)
      {
         cold_rec *c;

         li32(3, A(b));
         call_addr(fn_addr((void *)sh2ppc_inject_hook, SH2PPC_SIG_PTR));
         dead_test();
         c = cold_new(COLD_EXIT, bc_fwd(BO_FALSE, BI_CR0_EQ));
         cold_set_exit(c, 1, pc + 2, J.pend, insn, J.pend == 0 && J.pc_mem && J.insn_mem);
      }
   }
   if (!ended)
   {
      // 32 instructions without a block end; a handler call as the last one has left already
      const sh2blk_op *last = &b->op[b->n - 1];
      if (!(J.pend == 0 && J.pc_mem && J.insn_mem))
         exit_full(0, last->pc + 2, J.pend, last->insn);
   }
   for (i = 0; i < J.ncold; i++)
      emit_cold(&J.cold[i]);

   if (J.overflow)
      return -1;
   if (cc_used + J.P > cc_words)
   {
      sh2ppc_stats[SH2PPC_ST_FLUSHES]++;
      return 0;
   }
   cc_commit(cc_used, J.buf, J.P);
   b->code = cc_host + cc_used;
   for (i = 0; i < J.nlink; i++)
   {
      b->link[i].site = cc_used + J.link_site[i];
      b->link[i].orig = J.buf[J.link_site[i]];
      b->link[i].next = 0;
      b->link[i].linked = 0;
   }
#ifdef SH2PPC_SIM
   {
      u32 size;
      sh2ppc_sim_entry[cc_used] = (u32)((u8 *)b - sh2blk_arena_base(&size));
   }
#endif
   cc_used += J.P;
   b->jn_all = n_all;
   b->jn_native = n_native;
   b->jn_words = nwords;
   sh2ppc_stats[SH2PPC_ST_BLOCKS]++;
   sh2ppc_stats[SH2PPC_ST_INSNS] += n_all;
   sh2ppc_stats[SH2PPC_ST_NATIVE] += n_native;
   sh2ppc_stats[SH2PPC_ST_WORDS] += J.P;
   sh2ppc_stats[SH2PPC_ST_NWORDS] += nwords;
   return 1;
}

//////////////////////////////////////////////////////////////////////////////
// Links. A direct branch out of a block is a "b" that leads to the block's own way back to C until
// sh2ppc_link points it at the code of the target block. The records of the branches that jump to a block
// form a list (in_head, next) so that all of them can be pointed back when the block is discarded.

static u32 code_addr(const void *code)
{
   return cc_base + (u32)((const u32 *)code - cc_host) * 4;
}

static void cc_patch(u32 word, u32 insn)
{
   cc_commit(word, &insn, 1);
}

void sh2ppc_link(u32 rec, sh2blk *target)
{
   u32 size;
   sh2blk_link *l = (sh2blk_link *)(sh2blk_arena_base(&size) + rec);
   s32 off;

   if (!(sh2ppc_opt & OPT_LINK) || cc_state != 1 || !target->code || target->dead || rec + sizeof(*l) > size ||
       !l->site || l->linked)
      return;
   off = (s32)(code_addr(target->code) - (cc_base + l->site * 4));
   cc_patch(l->site, 0x48000000u | ((u32)off & 0x03FFFFFC));
   l->linked = 1;
   l->next = target->in_head;
   target->in_head = rec;
   sh2ppc_stats[SH2PPC_ST_LINKS]++;
}

void sh2ppc_cache_target(sh2blk *b)
{
   if ((sh2ppc_opt & OPT_IND) && cc_state == 1 && b->code && !b->dead)
   {
      const u32 i = JC_IDX(b->pc);
      jc[i * 2] = b->pc;
      jc[i * 2 + 1] = code_addr(b->code);
   }
}

void sh2ppc_discarded(sh2blk *b)
{
   u32 size, rec;
   u8 *arena = sh2blk_arena_base(&size);

   if (cc_state != 1)
      return;
   for (rec = b->in_head; rec; )
   {
      sh2blk_link *l = (sh2blk_link *)(arena + rec);
      cc_patch(l->site, l->orig);
      l->linked = 0;
      rec = l->next;
      l->next = 0;
      sh2ppc_stats[SH2PPC_ST_UNLINKS]++;
   }
   b->in_head = 0;
   if (b->code)
   {
      const u32 i = JC_IDX(b->pc);
      if (jc[i * 2] == b->pc)
      {
         jc[i * 2] = 0xFFFFFFFF;
         jc[i * 2 + 1] = stub_miss;
      }
   }
}

// Everything is discarded. Normally nothing runs and the code is simply forgotten; when it happens under
// running code (a handler or a store got here) that code must find its way back to C at the end of its
// block: its jumps are pointed back, sh2ppc_reset empties the indirect-branch cache.
void sh2ppc_flush_block(sh2blk *b)
{
   int i;

   if (!running || cc_state != 1)
      return;
   for (i = 0; i < 2; i++)
   {
      if (b->link[i].linked)
      {
         cc_patch(b->link[i].site, b->link[i].orig);
         b->link[i].linked = 0;
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

u32 sh2ppc_run(SH2_struct *sh, void *code, u32 budget)
{
   u32 r;

   sh2ppc_stats[SH2PPC_ST_ENTERS]++;
   running++;
#ifdef SH2PPC_SIM
   r = sh2ppc_sim_run(stub_run, sim_ctx_addr(sh), code_addr(code), budget);
#else
   r = ((u32 (*)(SH2_struct *, void *, u32))(uintptr_t)stub_run)(sh, code, budget);
#endif
   running--;
   return r;
}
