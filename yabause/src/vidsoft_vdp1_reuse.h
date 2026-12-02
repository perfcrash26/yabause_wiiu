/*  VDP1 on two threads and repeated VDP1 draws (VIDSOFT_ASYNC, vidsoft_vdp1_split / vidsoft_vdp1_reuse): the
    clock of the thread split and the test for a draw that repeats the one before. Used by the VDP1 thread
    functions and VIDSoftVdp1DrawStart.

    Not a header to share: it is a part of vidsoft.c, included there once at the place where its code
    belongs, so the loops stay in one translation unit with their callers.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
// the time the calling thread has worked (threads.h), to balance the two VDP1 threads
static u32 v1_now_us(void) { return YabThreadUsec(); }

// VDP1 repeated draws (NiGHTS draws every frame but changes its command list every second frame).
// A draw is a function of the command RAM, the registers at its start and the frame buffer it starts from,
// of which only the part outside the erased area survives the erase. When all three equal those of the draw
// before, the result is the picture that draw left, which is now the front buffer: it is copied instead.
// 1 = do that, 2 = draw anyway and compare with the front buffer (statistics), 0 = off. 16-bit frame buffer only.
PORT_SWITCH_DEF(vidsoft_vdp1_reuse);
u32 vidsoft_vdp1_reuse_why[8];     // not a repeat because of: no previous, RAM, frame buffer written, registers, manual erase; [5..7] first differing register byte offsets
u32 vidsoft_vdp1_reuse_stats[4];   // draws, reused (or checked), check mismatches, rejected by the frame buffer test
static int v1r_valid, v1r_manerase;
static Vdp1 v1r_regs;
static u8 * v1r_target = NULL;     // the buffer the previous draw drew into
static u8 * v1r_saved = NULL;      // the previous draw's starting frame buffer outside its erased area
static volatile int v1r_fb_touched = 1;   // the frame buffers were written by something else than a draw
static u8 * volatile v1r_copy_from = NULL;
static u8 * volatile v1r_verify_with = NULL;

// mode 0: save the part of the 512x256 16-bit buffer that the erase of this draw leaves alone; 1: compare it
static int V1ROutside(const u8 * fb, const Vdp1 * regs, int compare)
{
   int erase = ((regs->FBCR & 2) == 0) || Vdp1External.manualerase;
   int h = (regs->EWRR & 0x1FF) + 1, w = ((regs->EWRR >> 6) & 0x3F8) + 8;
   int y0 = regs->EWLR & 0x1FF, x0 = (regs->EWLR >> 6) & 0x1F8, y;
   u8 * o = v1r_saved;
   if (h > 256) h = 256;
   if (w > 512) w = 512;
   for (y = 0; y < 256; y++)
   {
      const u8 * row = fb + y * 512 * 2;
      int a = 0, b = 512;       // erased columns of this row: [a, b), empty when a >= b
      int k;
      if (erase && y >= y0 && y < h && x0 < w) { a = x0; b = w; } else { a = 512; b = 512; }
      for (k = 0; k < 2; k++)
      {
         int from = k ? b : 0, to = k ? 512 : a, n;
         if (a >= b) { if (k) break; from = 0; to = 512; }
         n = (to - from) * 2;
         if (n <= 0) continue;
         if (compare) { if (memcmp(o, row + from * 2, n)) return 0; }
         else memcpy(o, row + from * 2, n);
         o += n;
      }
   }
   return 1;
}
