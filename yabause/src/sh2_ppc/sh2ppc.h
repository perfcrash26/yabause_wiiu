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

#ifndef SH2PPC_H
#define SH2PPC_H

#include "sh2core.h"
#include "sh2blk.h"

/* WHAT IT DOES

   A block of sh2blk.c (same start, same end rules, same invalidation) is turned into PowerPC code the first
   time it runs in mode 4. The code performs the block on the SH2_struct it is given (the blocks are shared by
   both CPUs). Whenever it returns to the block loop of sh2blk.c, PC, the cycle count, the registers and
   "instruction" hold what the handlers of mode 2 would have left.

   FROM BLOCK TO BLOCK (sh2ppc_run)

   The loop of sh2blk.c is "while (cycles < budget) run the block at PC". Generated code performs the same
   test at the end of every block, with the cycle count and the budget in host registers, and then goes on
   to the next block without C when it can:
     - a direct branch (bf, bt, bf/s, bt/s, bra, bsr, the end of a 32-instruction block) jumps straight to the
       code of its target once sh2ppc_link has patched it (a LINK). Until then, and again after the target
       was discarded, the jump leads back to C with the record of the branch, and C looks the block up;
     - an indirect branch (jmp, jsr, rts, braf, bsrf) and every block end left to a handler (rte, trapa, sleep,
       ldc SR, a stalled mov.l ...) looks regs.PC up in a small direct-mapped table of {PC, code} pairs and
       returns to C on a miss; C fills the entry.
   A link or a table entry is only ever made by C for the block its own lookup found for that PC, and
   sh2ppc_discarded takes both away the moment the block is discarded (by a store, by the same code being
   built through another mirror, by the test hook of mode 5); SH2BlkFlushAll empties the table and, when
   it happens under running code, points every jump back. So generated code reaches exactly the blocks the
   loop of sh2blk.c would have looked up, after the same budget test. Interrupts and the idle pre-pass are
   untouched: they happen in SH2InterpreterExec before the loop, once per call.

   While generated code runs, sh->cycles is stale: the count lives in a host register and is written back
   before every call of a handler or of a memory function (which find the value mode 2 gives them) and at
   every return to C.

   GUEST REGISTERS (sh2_jit_opt bit 64, sh2_jit_pin)

   SR and the eleven most used of R0-R15 live in host registers r14-r25 from the moment C starts generated
   code until it returns; the others stay in the context. Every call of an interpreter handler and of a memory
   WRITE function is bracketed by the stubs: all of them are written to the context before the call and read
   back after it, so the callee may read or change any register. Memory READ functions are called without
   that; they never touch the registers of the context (only YabSetError's report prints them).

   T (sh2_jit_opt bit 256, needs SR in a host register) is kept in condition register bit cr2[EQ] while
   generated code runs: compares, tst, dt and the shifts set the bit, bt/bf branch on it. Bit 0 of the SR
   register is stale meanwhile; the bit is folded into SR whenever SR goes to the context or is read as a
   whole, and set from SR when SR is read back. C functions keep cr2.

   MEMORY WITHOUT C (bit 128): the stubs serve Low Work RAM and the data array (0x8/0xC.......: plain memory
   while the cache emulation is off, and generated code only runs then); a byte load whose address is the
   free-running timer's status register (0xFFFFFE11, polled by the slave CPU) reads sh->onchip.FTCSR as
   OnchipReadByte does; mov.l / mov.w @Rm,Rn call their handler only for the CD block (sh2_check_wait).

   Each instruction is either NATIVE (PowerPC instructions that do what its handler does, on the host
   registers or on the context) or a CALL of its interpreter handler. Which kinds are native is a
   table in sh2ppc.c; sh2ppc_native_max and sh2ppc_opt switch parts off to find a wrong one.

   Memory: a native load or store tests the address inline. High Work RAM (0x06000000-0x07FFFFFF and its
   0x2....... mirror) is read and written directly: both machines are big-endian. A direct store first tests
   the page count of sh2blk_pages, as SH2BLK_WRITE_CHECK does, and takes the slow path when a block lives on
   the page. Everything else goes through a stub that does the same for Low Work RAM and otherwise calls the
   function the handler calls (sh->MappedMemoryRead... / Write...). mov.l / mov.w @Rm,Rn outside High Work RAM
   call their handler, which keeps sh2_check_wait.

   Discarded blocks: only a call into C can discard a block (a direct store never touches a page with blocks),
   so after every such call that is not the end of the block the code tests the block's "dead" byte and
   leaves with the number of instructions done; sh2blk.c then finishes the block by fetching, as it does
   when the stop handler runs in mode 2. A discarded block that has run its last instruction goes on to the
   next block like any other. Its code is never entered again (nothing jumps to it) and is freed with
   everything else when the code cache or the block arena fills up (SH2BlkFlushAll).

   WHERE THE CODE LIVES

   Wii U: the codegen area (OSGetCodegenVirtAddrRange), written only between OSSwitchSecCodeGenMode(RW) and
   (RX) with the caches flushed, and only on the codegen core, which must be the core of the emulation
   thread. Linking and unlinking patch one word the same way; they may run in a handler or a store called
   from generated code, which is back in execute mode before the call returns. Anything else: plain memory, run by the small PowerPC simulator of sh2ppc_sim.c so that the code
   generator can be tested on the development host (define SH2PPC_PLAIN_MEMORY to force this on the Wii U). */

#define SH2PPC_OPS(X) \
   X(undecoded) X(add) X(addi) X(addc) X(addv) X(y_and) X(andi) X(andm) X(bf) X(bfs) X(bra) X(braf) X(bsr) \
   X(bsrf) X(bt) X(bts) X(clrmac) X(clrt) X(cmpeq) X(cmpge) X(cmpgt) X(cmphi) X(cmphs) X(cmpim) X(cmppl) \
   X(cmppz) X(cmpstr) X(div0s) X(div0u) X(div1) X(dmuls) X(dmulu) X(dt) X(extsb) X(extsw) X(extub) X(extuw) \
   X(jmp) X(jsr) X(ldcgbr) X(ldcmgbr) X(ldcmsr) X(ldcmvbr) X(ldcsr) X(ldcvbr) X(ldsmach) X(ldsmacl) \
   X(ldsmmach) X(ldsmmacl) X(ldsmpr) X(ldspr) X(macl) X(macw) X(mov) X(mova) X(movbl) X(movbl0) X(movbl4) \
   X(movblg) X(movbm) X(movbp) X(movbs) X(movbs0) X(movbs4) X(movbsg) X(movi) X(movli) X(movll) X(movll0) \
   X(movll4) X(movllg) X(movlm) X(movlp) X(movls) X(movls0) X(movls4) X(movlsg) X(movt) X(movwi) X(movwl) \
   X(movwl0) X(movwl4) X(movwlg) X(movwm) X(movwp) X(movws) X(movws0) X(movws4) X(movwsg) X(mull) X(muls) \
   X(mulu) X(neg) X(negc) X(nop) X(y_not) X(y_or) X(ori) X(orm) X(rotcl) X(rotcr) X(rotl) X(rotr) X(rte) \
   X(rts) X(sett) X(shal) X(shar) X(shll) X(shll2) X(shll8) X(shll16) X(shlr) X(shlr2) X(shlr8) X(shlr16) \
   X(stcgbr) X(stcmgbr) X(stcmsr) X(stcmvbr) X(stcsr) X(stcvbr) X(stsmach) X(stsmacl) X(stsmmach) \
   X(stsmmacl) X(stsmpr) X(stspr) X(sub) X(subc) X(subv) X(swapb) X(swapw) X(tas) X(trapa) X(tst) X(tsti) \
   X(tstm) X(y_xor) X(xori) X(xorm) X(xtrct) X(sleep)

enum
{
   SH2K_none = 0,	/* a handler this list does not know: always called */
#define SH2PPC_X(n) SH2K_##n,
   SH2PPC_OPS(SH2PPC_X)
#undef SH2PPC_X
   SH2K_COUNT
};

/* the kind of every instruction word, from the handler the interpreter's own decoder gave it
   (filled by SH2InterpreterInit, SH-2 model) */
extern u8 sh2ppc_kind[0x10000];
extern const char *const sh2ppc_kind_name[SH2K_COUNT];

/* switches for finding a wrong instruction: kinds above native_max call their handler;
   opt bits: 1 direct High Work RAM access, 2 Low Work RAM in the stubs, 4 native branches, 8 native delay slots,
   16 direct branches jump straight to their target block (links), 32 indirect branches look their target up
   in generated code, 64 guest registers in host registers (sh2ppc_pin: which ones), 128 more memory without C:
   the on-chip timer status byte and the data array without C, PC-relative loads from Low Work RAM inline,
   256 T in a condition register bit: compares set it and bt/bf branch on it directly */
extern int sh2ppc_native_max;
extern int sh2ppc_opt;
extern int sh2ppc_pin;
/* 1: count per block run (sh2ppc_stats 8..11); 2: also the histogram of executed kinds (sh2ppc_hist) */
extern int sh2ppc_count;

enum
{
   SH2PPC_ST_BLOCKS,      /* blocks compiled */
   SH2PPC_ST_INSNS,       /* their guest instructions (delay slots included) */
   SH2PPC_ST_NATIVE,      /* of those native */
   SH2PPC_ST_WORDS,       /* host instructions written, cold paths included */
   SH2PPC_ST_NWORDS,      /* host instructions on the straight path of native guest instructions */
   SH2PPC_ST_FLUSHES,     /* code cache full */
   SH2PPC_ST_STOPPED,     /* blocks left because they were discarded while they ran */
   SH2PPC_ST_FALLBACK,    /* blocks run by their handlers because they could not be compiled */
   SH2PPC_ST_X_BLOCKS,    /* executed (sh2ppc_count): blocks, guest instructions, native ones, their host instructions */
   SH2PPC_ST_X_INSNS,
   SH2PPC_ST_X_NATIVE,
   SH2PPC_ST_X_NWORDS,
   SH2PPC_ST_LINKS,       /* direct branches patched to jump to their target block */
   SH2PPC_ST_UNLINKS,     /* and patched back because the target was discarded */
   SH2PPC_ST_ENTERS,      /* runs of generated code started from C */
   SH2PPC_ST_COUNT
};
extern u64 sh2ppc_stats[SH2PPC_ST_COUNT];
extern u64 sh2ppc_hist[SH2K_COUNT];
extern u64 sh2ppc_reguse[16];
void sh2ppc_count_regs(u32 insn);

/* 1 when compiled blocks can run here; sets the code cache up on the first call */
int sh2ppc_ready(void);
/* forget every compiled block (the stubs stay) */
void sh2ppc_reset(void);
/* compile b for mode sh2_block (5 adds the discard test hook). 1 done (b->code set), 0 the code cache is
   full (flush everything and look the block up again), -1 cannot be compiled */
int sh2ppc_compile(SH2_struct *sh, sh2blk *b);
/* run compiled code on sh, starting with the block at code, until the cycle count reaches budget or a block
   must be looked up, compiled or finished by C. Returns
     0                    cycles >= budget (tested where sh2blk.c tests it: between blocks)
     1 .. 33              the block was discarded while it ran and stopped after that many instructions
     SH2PPC_RET_LOOKUP    budget is left, the block at regs.PC must be looked up
     SH2PPC_RET_LINK | r  the same, and r is the link record (offset in the block arena) of the direct branch
                          that got there: sh2ppc_link makes it jump straight to the block next time */
u32 sh2ppc_run(SH2_struct *sh, void *code, u32 budget);
#define SH2PPC_RET_LOOKUP 0x40000000u
#define SH2PPC_RET_LINK   0x80000000u
void sh2ppc_link(u32 rec, sh2blk *target);
/* the block at b->pc is b, compiled: indirect branches may find it without C */
void sh2ppc_cache_target(sh2blk *b);
/* b was discarded: nothing may jump to its code any more */
void sh2ppc_discarded(sh2blk *b);
/* everything is being discarded (called per block before sh2ppc_reset) */
void sh2ppc_flush_block(sh2blk *b);
/* mode 5: called by the compiled block after its first instruction */
void sh2ppc_inject_hook(sh2blk *b);

enum { SH2PPC_SIG_CTX, SH2PPC_SIG_PTR };   /* C functions generated code calls: void f(SH2_struct *), void f(void *) */

#if !defined(__wut__) || defined(SH2PPC_PLAIN_MEMORY)
#define SH2PPC_SIM 1
/* sh2ppc_sim.c: run generated code that lives in plain memory. Addresses in that code are made-up 32-bit
   ones; the regions say what they stand for. */
enum { SIMR_CTX, SIMR_T2, SIMR_BYTES, SIMR_VARS, SIMR_STACK, SIMR_CODE, SIMR_WORDS };
typedef struct
{
   u32 base;
   u32 size;
   void *host;
   int kind;
} sh2ppc_region;
#define SIM_FN_BASE    0x40000000u  /* + 16 * index of a registered function */
#define SIM_FNCTX_BASE 0x4F000000u  /* + 16 * (0-2 read byte/word/long, 3-5 write) through the context */
#define SIM_MAGIC_LR   0xFFFFFFF0u
void sh2ppc_sim_region(u32 base, u32 size, void *host, int kind);
u32 sh2ppc_sim_addr(const void *host);
u32 sh2ppc_sim_fn(void *fn, int sig);
u32 sh2ppc_sim_run(u32 pc, u32 r3, u32 r4, u32 r5);
/* per word of the code cache: not 0 where a block starts (its offset in the block arena), for counting */
extern u32 *sh2ppc_sim_entry;
void sh2blk_count_run(u32 arena_offset);
extern u64 sh2ppc_sim_count[4];
extern u32 sh2ppc_sim_stub_end;
/* where the stubs start, in address order, for the simulator's report */
#define SIM_STUBS 11
extern u32 sh2ppc_sim_stub_start[SIM_STUBS];
extern const char *const sh2ppc_sim_stub_name[SIM_STUBS];
#endif

#endif
