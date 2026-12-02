/*  The block-timed SH-2 core (block cache, PowerPC recompiler) as an SH-2 core of its own: SH2PPC.

    Part of sh2int.c, included at its end when the build has SH2_PPC: the core is the interpreter with another Exec,
    and its tables are built from the interpreter's own instruction handlers and fetch functions, which are static
    there. Everything else of the core is in this folder (sh2blk.c, sh2ppc.c, sh2ppc_sim.c).

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#include "sh2blk.h"
#include "sh2ppc.h"

static int SH2PPCInit(enum SHMODELTYPE model, SH2_struct *msh, SH2_struct *ssh)
{
   int i;
   int ret = SH2InterpreterInit(model, msh, ssh);

   if (ret != 0 || model != SHMT_SH2)
      return ret;

   // Block-end opcodes of the block timing modes (sh2blk.h)
   for (i = 0; i < 0x10000; i++)
   {
      opcodefunc f = msh->opcodes[i];
      u8 flags = 0;
      if (f == &SH2bfs || f == &SH2bts || f == &SH2bra || f == &SH2braf || f == &SH2bsr || f == &SH2bsrf ||
          f == &SH2jmp || f == &SH2jsr || f == &SH2rts || f == &SH2rte)
         flags = SH2BLK_END | SH2BLK_DELAY;
      else if (f == &SH2bf || f == &SH2bt || f == &SH2trapa || f == &SH2sleep || f == &SH2ldcsr ||
               f == &SH2ldcmsr || f == &SH2undecoded)
         flags = SH2BLK_END;
      sh2blk_flags[i] = flags;
      {
         // the kind of the instruction for the recompiler (sh2ppc.h), from the same decoder
         u8 k = SH2K_none;
#define SH2PPC_X(n) if (f == &SH2##n) k = SH2K_##n;
         SH2PPC_OPS(SH2PPC_X)
#undef SH2PPC_X
         sh2ppc_kind[i] = k;
      }
   }
   for (i = 0; i < 0x100; i++)
      sh2blk_area[i] = msh->fetchlist[i] == FetchBios ? SH2BLK_AREA_BIOS :
                       msh->fetchlist[i] == FetchLWram ? SH2BLK_AREA_LWRAM :
                       msh->fetchlist[i] == FetchHWram ? SH2BLK_AREA_HWRAM : SH2BLK_AREA_NONE;
   SH2BlkFlushAll();
   return 0;
}

static void SH2PPCDeInit(void)
{
   SH2InterpreterDeInit();
   SH2BlkDeInit();
}

static FASTCALL void SH2PPCExec(SH2_struct *context, u32 cycles)
{
   if (context->model != SHMT_SH2)
   {
      SH2InterpreterExec(context, cycles);   // the SH-1 of the CD block
      return;
   }
   // as SH2InterpreterExec up to its instruction loop
   SH2HandleInterrupts(context);
   if (!yabsys.sh2_cache_enabled)
   {
      if (context->isIdle)
         SH2idleParse(context, cycles);
      else
         SH2idleCheck(context, cycles);
   }
   // Block timing: the budget is tested between blocks only (sh2blk.h)
   SH2BlkExec(context, cycles);
}

SH2Interface_struct SH2PPC = {
   SH2CORE_PPC,
   "SH2 block cache and PowerPC recompiler",

   SH2PPCInit,
   SH2PPCDeInit,
   SH2InterpreterReset,
   SH2PPCExec,

   SH2InterpreterGetRegisters,
   SH2InterpreterGetGPR,
   SH2InterpreterGetSR,
   SH2InterpreterGetGBR,
   SH2InterpreterGetVBR,
   SH2InterpreterGetMACH,
   SH2InterpreterGetMACL,
   SH2InterpreterGetPR,
   SH2InterpreterGetPC,

   SH2InterpreterSetRegisters,
   SH2InterpreterSetGPR,
   SH2InterpreterSetSR,
   SH2InterpreterSetGBR,
   SH2InterpreterSetVBR,
   SH2InterpreterSetMACH,
   SH2InterpreterSetMACL,
   SH2InterpreterSetPR,
   SH2InterpreterSetPC,

   SH2InterpreterSendInterrupt,
   SH2InterpreterGetInterrupts,
   SH2InterpreterSetInterrupts,

   NULL  // SH2WriteNotify not used
};
