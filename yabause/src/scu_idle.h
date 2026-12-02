/*  SCU DSP: whole turns of an idle loop are skipped (SCU_IDLE_SKIP, portgroups.h).

    A part of scu.c, included there before ScuExec (it uses the DSP state that is static in that file).

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#include "portgroups.h"
PORT_SWITCH_DEF(scu_idle_skip);
u32 scu_idle_skipped;

// Idle loop of a program that has nothing to do (MSHvSF spends every DSP cycle here in fights):
//   X: NOP   X+1: JMP X   X+2: NOP (delay slot)
// One turn leaves the DSP exactly as it was, so whole turns are skipped and the rest runs normally.
// Called at the top of ScuExec's instruction loop; returns 1 when no cycle of the budget is left.
static INLINE int ScuDspSkipIdle(u32 * timing, int real_timing)
{
   if (*timing > 3 && (u32)ScuDsp->jmpaddr == 0xFFFFFFFF && ScuDsp->PC <= 0xFD &&
       ScuDsp->ProgramRam[ScuDsp->PC] == 0 &&
       ScuDsp->ProgramRam[ScuDsp->PC + 1] == (0xD0000000 | ScuDsp->PC) &&
       ScuDsp->ProgramRam[ScuDsp->PC + 2] == 0 &&
       ScuBP->numcodebreakpoints == 0 && !(real_timing && (scu_dma_queue[0].status == DMA_ACTIVE)))
   {
      // what the three instructions leave behind
      ScuDsp->ALU.all = ScuDsp->AC.part.L;
      ScuDsp->MUL.all = (s64)ScuDsp->RX * (s64)ScuDsp->RY;
      incFlg[0] = incFlg[1] = incFlg[2] = incFlg[3] = 0;
      ScuDsp->delayed = 1;
      scu_idle_skipped += *timing / 3;
      *timing %= 3;
      if (*timing == 0)
         return 1;
   }
   return 0;
}
