/*  VDP1 line loops of the port: a line drawn with the command decoded once (VIDSOFT_FAST, vidsoft_vdp1_fast).
    Used by DrawLine.

    Not a header to share: it is a part of vidsoft.c, included there once at the place where its code
    belongs, so the loops stay in one translation unit with their callers.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
// ---------------------------------------------------------------------------------------------------------
// Fast line: DrawLineCallback + getpixel + putpixel / putpixel8 with the command decoded once per line and no
// indirect calls. Every test and every expression that reaches the framebuffer is the one of the functions
// above; the globals currentPixel / currentPixelIsVisible are kept in step for the paths that still use them.
PORT_SWITCH_DEF(vidsoft_vdp1_fast);
u32 vidsoft_vdp1_stats[2];   // lines drawn by the fast line / by the callback path (statistics only)

typedef struct {
   int mode;               // (CMDPMOD >> 3) & 7, never 7 here
   int isTextured, endcodesEnabled, SPD, hflip;
   u32 rowbase;            // character address of the texture row of this line
   u32 colorlut;
   u16 colorbank;
   int untexturedColor;
   int cw;                 // characterWidth
   int mesh, msbon, cc;    // CMDPMOD bits 8, 15 and 0-2
   int noclip;             // 1: no pixel of the line is clipped
   int dil;                // 0: no test; 1: skip even lines; 2: skip odd lines (CheckDil)
   int stepnz;             // gouraud steps are not all zero
   int interlace;
   double texturestep, xredstep, xgreenstep, xbluestep;
   // vdp1_fast=2: (int)(i * texturestep) and (int) of the gouraud values without conversions
   int track;              // tracking on for this line
   int tfast, tcs;         // texture step: usable for this line, current value
   double di, tnext;       // (double)i of the next pixel, tcs + 1
   int giv[3];             // gouraud r, g, b: current integer value, valid while glo <= v < ghi
   double glo[3], ghi[3];
   int endcodesdetected, previousStep;
   int row_lo, row_hi;      // frame buffer rows of this VDP1 thread
} Vdp1FastLine;

// (int)v for a gouraud value: while v stays inside [giv, giv + 1) the integer is known without converting
static INLINE __attribute__((always_inline)) int Vdp1GouraudInt(Vdp1FastLine * c, const int k, double v)
{
   int iv;
   if (v >= c->glo[k] && v < c->ghi[k])
      return c->giv[k];
   iv = (int)v;
   if (c->track && iv > 0 && iv < 0x100000)
   {
      c->giv[k] = iv;
      c->glo[k] = iv;
      c->ghi[k] = iv + 1;
   }
   else
      c->glo[k] = c->ghi[k] = 0.0;   // empty range: convert every time
   return iv;
}

static INLINE __attribute__((always_inline)) int Vdp1FastPixel(Vdp1FastLine * c, const int mode, const int ps16, int x, int y, int i, Vdp1* regs, vdp1cmd_struct * cmd, u8* ram, u8* back_framebuffer)
{
   int currentStep, idx, px, vis;

   if (c->stepnz)
   {
      leftColumnColor.r += c->xredstep;
      leftColumnColor.g += c->xgreenstep;
      leftColumnColor.b += c->xbluestep;
   }
   if (c->tfast)
   {
      // i goes up by one per pixel from 0, so di == (double)i; the product is the one of the line below
      double p = c->di * c->texturestep;
      c->di += 1.0;
      while (p >= c->tnext)
      {
         c->tcs++;
         c->tnext += 1.0;
      }
      currentStep = c->tcs;
   }
   else
   currentStep = (int)i * c->texturestep;
   idx = c->hflip ? c->cw - currentStep - 1 : currentStep;

   switch (mode)
   {
   case 0x0: //4bpp bank
      px = Vdp1ReadPattern16(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 0xf)
         goto endcode;
      if (!((px == 0) && !c->SPD))
         px = (c->colorbank & 0xfff0) | px;
      vis = 0xf;
      break;
   case 0x1: //4bpp lut
      px = Vdp1ReadPattern16(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 0xf)
         goto endcode;
      if (!(px == 0 && !c->SPD))
         px = V1ReadWord(ram, (px * 2 + c->colorlut) & 0x7FFFF);
      vis = 0xffff;
      break;
   case 0x2: //8bpp bank (64 color)
      px = Vdp1ReadPattern64(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 63)
         px = 0;
      if (!((px == 0) && !c->SPD))
         px = (c->colorbank & 0xffc0) | px;
      vis = 0x3f;
      break;
   case 0x3: //128 color
      px = Vdp1ReadPattern128(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 0xff)
         goto endcode;
      if (!((px == 0) && !c->SPD))
         px = (c->colorbank & 0xff80) | px;
      vis = 0x7f;
      break;
   case 0x4: //256 color
      px = Vdp1ReadPattern256(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 0xff)
         goto endcode;
      vis = 0xff;
      if (!((px == 0) && !c->SPD))
         px = (c->colorbank & 0xff00) | px;
      break;
   default: //16bpp bank (5) and the prohibited mode 6
      px = Vdp1ReadPattern64k(c->rowbase, idx, ram);
      if (c->isTextured && c->endcodesEnabled && px == 0x7fff)
         goto endcode;
      if (!(px & 0x8000) && !c->SPD)
         px = 0;
      vis = 0xffff;
      break;
   }
   if (!c->isTextured)
      px = c->untexturedColor;
   currentPixel = px;
   currentPixelIsVisible = vis;

   if (ps16)
   {
      // putpixel
      u16* iPix;
      int y2;
      if (c->dil && ((c->dil == 1) ? ((y & 1) == 0) : (y & 1)))
         goto done;
      y2 = y / c->interlace;
      if (y2 < c->row_lo || y2 >= c->row_hi)
         goto done;
      iPix = &((u16 *)back_framebuffer)[(y2 * vdp1width) + x];
      if (iPix >= (u16*)(back_framebuffer + 0x40000))
         goto done;
      if (c->mesh && (x ^ y2) & 1)
         goto done;
      if (!c->noclip && IsClipped(x, y, regs, cmd))
         goto done;
      if (c->msbon)
      {
         if (px) {
            *iPix |= 0x8000;
            goto done;
         }
      }
      if (c->SPD || (px & vis))
      {
         switch (c->cc)
         {
         case 0:	// replace
            if (!((px == 0) && !c->SPD))
               *(iPix) = px;
            break;
         case 1: // shadow
            if (*(iPix) & (1 << 15)) // only if MSB of framebuffer data is set
               *(iPix) = alphablend16(*(iPix), 0, (1 << 7)) | (1 << 15);
            break;
         case 2: // half luminance
            *(iPix) = ((px & ~0x8421) >> 1) | (1 << 15);
            break;
         case 3: // half transparent
            if (*(iPix) & (1 << 15))//only if MSB of framebuffer data is set
               *(iPix) = alphablend16(*(iPix), px, (1 << 7)) | (1 << 15);
            else
               *(iPix) = px;
            break;
         case 4: //gouraud
            if ((c->mode != 5) && (c->mode != 1) &&
               Vdp1GouraudInt(c, 1, leftColumnColor.g) == 16 &&
               Vdp1GouraudInt(c, 2, leftColumnColor.b) == 16)
            {
               int cadd = (int)(leftColumnColor.r - 0x10);
               if (cadd < 0) cadd = 0;
               px = px + cadd;
               currentPixel = px;
               *(iPix) = px;
               break;
            }
            *(iPix) = COLOR(
               gouraudAdjust(
                  px & 0x001F,
                  Vdp1GouraudInt(c, 0, leftColumnColor.r)),
               gouraudAdjust(
                  (px & 0x03e0) >> 5,
                  Vdp1GouraudInt(c, 1, leftColumnColor.g)),
               gouraudAdjust(
                  (px & 0x7c00) >> 10,
                  Vdp1GouraudInt(c, 2, leftColumnColor.b))
            );
            break;
         default:
            *(iPix) = alphablend16(COLOR(Vdp1GouraudInt(c, 0, leftColumnColor.r), Vdp1GouraudInt(c, 1, leftColumnColor.g), Vdp1GouraudInt(c, 2, leftColumnColor.b)), px, (1 << 7)) | (1 << 15);
            break;
         }
      }
   }
   else
   {
      // putpixel8
      int y2 = y / c->interlace;
      u8 * iPix = &back_framebuffer[(y2 * vdp1width) + x];
      if (y2 < c->row_lo || y2 >= c->row_hi)
         goto done;
      if (iPix >= (back_framebuffer + 0x40000))
         goto done;
      if (c->dil && ((c->dil == 1) ? ((y & 1) == 0) : (y & 1)))
         goto done;
      px &= 0xFF;
      currentPixel = px;
      if (c->mesh && ((x ^ y2) & 1))
         goto done;
      if (!c->noclip && IsClipped(x, y, regs, cmd))
         goto done;
      if (c->SPD || (px & vis))
      {
         if (!((px == 0) && !c->SPD))
            *(iPix) = px;
      }
   }
   goto done;

endcode:
   currentPixel = px;   // as getpixel leaves it
   if (currentStep != c->previousStep) {
      c->previousStep = currentStep;
      c->endcodesdetected++;
   }
done:
   if (c->endcodesdetected == 2) return -1;
   return 0;
}

// iterateOverLine with Vdp1FastPixel as the callback
static INLINE __attribute__((always_inline)) int Vdp1FastLineRunM(const int mode, const int ps16, int x1, int y1, int x2, int y2, int greedy, Vdp1FastLine * c, Vdp1* regs, vdp1cmd_struct * cmd, u8 * ram, u8* back_framebuffer) {
	int i, a, ax, ay, dx, dy;

	a = i = 0;
	dx = x2 - x1;
	dy = y2 - y1;
	ax = (dx >= 0) ? 1 : -1;
	ay = (dy >= 0) ? 1 : -1;

	if(abs(dx) > 999 || abs(dy) > 999)
		return INT_MAX;

	if (abs(dx) > abs(dy)) {
		if (ax != ay) dx = -dx;

		for (; x1 != x2; x1 += ax, i++) {
			if (Vdp1FastPixel(c, mode, ps16, x1, y1, i, regs, cmd, ram, back_framebuffer) != 0) return i + 1;

			a += dy;
			if (abs(a) >= abs(dx)) {
				a -= dx;
				y1 += ay;

				if (greedy) {
					i ++;
					if (ax == ay) {
						if (Vdp1FastPixel(c, mode, ps16, x1 + ax, y1 - ay, i, regs, cmd, ram, back_framebuffer) != 0)
							return i + 1;
					} else {
						if (Vdp1FastPixel(c, mode, ps16, x1, y1, i, regs, cmd, ram, back_framebuffer) != 0)
							return i + 1;
					}
				}
			}
		}

		Vdp1FastPixel(c, mode, ps16, x2, y2, i, regs, cmd, ram, back_framebuffer);
		i ++;
	} else {
		if (ax != ay) dy = -dy;

		for (; y1 != y2; y1 += ay, i++) {
			if (Vdp1FastPixel(c, mode, ps16, x1, y1, i, regs, cmd, ram, back_framebuffer) != 0) return i + 1;

			a += dx;
			if (abs(a) >= abs(dy)) {
				a -= dy;
				x1 += ax;

				if (greedy) {
					i ++;
					if (ay == ax) {
						if (Vdp1FastPixel(c, mode, ps16, x1, y1, i, regs, cmd, ram, back_framebuffer) != 0)
							return i + 1;
					} else {
						if (Vdp1FastPixel(c, mode, ps16, x1 - ax, y1 + ay, i, regs, cmd, ram, back_framebuffer) != 0)
							return i + 1;
					}
				}
			}
		}

		Vdp1FastPixel(c, mode, ps16, x2, y2, i, regs, cmd, ram, back_framebuffer);
		i ++;
	}

	return i;
}

#define VDP1_FAST_RUN(M) static int Vdp1FastLineRun##M##_16(int x1, int y1, int x2, int y2, int greedy, Vdp1FastLine * c, Vdp1* regs, vdp1cmd_struct * cmd, u8 * ram, u8* back_framebuffer) \
   { return Vdp1FastLineRunM(M, 1, x1, y1, x2, y2, greedy, c, regs, cmd, ram, back_framebuffer); } \
   static int Vdp1FastLineRun##M##_8(int x1, int y1, int x2, int y2, int greedy, Vdp1FastLine * c, Vdp1* regs, vdp1cmd_struct * cmd, u8 * ram, u8* back_framebuffer) \
   { return Vdp1FastLineRunM(M, 0, x1, y1, x2, y2, greedy, c, regs, cmd, ram, back_framebuffer); }
VDP1_FAST_RUN(0)
VDP1_FAST_RUN(1)
VDP1_FAST_RUN(2)
VDP1_FAST_RUN(3)
VDP1_FAST_RUN(4)
VDP1_FAST_RUN(5)

static int Vdp1FastLineRun(int x1, int y1, int x2, int y2, int greedy, Vdp1FastLine * c, Vdp1* regs, vdp1cmd_struct * cmd, u8 * ram, u8* back_framebuffer)
{
   typedef int (*run_t)(int, int, int, int, int, Vdp1FastLine *, Vdp1*, vdp1cmd_struct *, u8 *, u8*);
   static const run_t run[6][2] = {
      { Vdp1FastLineRun0_8, Vdp1FastLineRun0_16 }, { Vdp1FastLineRun1_8, Vdp1FastLineRun1_16 },
      { Vdp1FastLineRun2_8, Vdp1FastLineRun2_16 }, { Vdp1FastLineRun3_8, Vdp1FastLineRun3_16 },
      { Vdp1FastLineRun4_8, Vdp1FastLineRun4_16 }, { Vdp1FastLineRun5_8, Vdp1FastLineRun5_16 } };
   // mode 6 behaves like 5 (getpixel); 7 never gets here
   return run[c->mode > 5 ? 5 : c->mode][vdp1pixelsize == 2](x1, y1, x2, y2, greedy, c, regs, cmd, ram, back_framebuffer);
}

// Decode the command for one line. Returns 0 when the line has to take the callback path.
static int Vdp1FastLineSetup(Vdp1FastLine * c, int x1, int y1, int x2, int y2, double linenumber, double texturestep, double xredstep, double xgreenstep, double xbluestep, Vdp1* regs, vdp1cmd_struct *cmd)
{
   int currentShape = cmd->CMDCTRL & 0x7;
   int flip = (cmd->CMDCTRL & 0x30) >> 4;
   int line = linenumber;   // as getpixel(linedata->linenumber, ...) converts it
   u32 characterAddress = cmd->CMDSRCA << 3;

   c->mode = (cmd->CMDPMOD >> 3) & 0x7;
   if (c->mode == 7)
      return 0;   // no case in getpixel: the pixel of the previous call is reused
   if (vdp1interlace != 1 && vdp1interlace != 2)
      return 0;
   c->colorbank = cmd->CMDCOLR;
   c->colorlut = (u32)c->colorbank << 3;
   c->SPD = ((cmd->CMDPMOD & 0x40) != 0);
   c->endcodesEnabled = ((cmd->CMDPMOD & 0x80) == 0) ? 1 : 0;
   c->isTextured = 1;
   c->untexturedColor = 0;
   if (currentShape == 4 || currentShape == 5 || currentShape == 6) {
      c->isTextured = 0;
      c->untexturedColor = cmd->CMDCOLR;
   }
   c->cw = characterWidth;
   c->hflip = flip & 1;
   if (flip & 2)
      line = characterHeight - line - 1;
   switch (c->mode)
   {
   case 0: case 1:
      c->rowbase = characterAddress + (line*(characterWidth >> 1));
      break;
   case 2: case 3: case 4:
      c->rowbase = characterAddress + (line*characterWidth);
      break;
   default:
      c->rowbase = characterAddress + (line*characterWidth * 2);
      break;
   }
   c->mesh = cmd->CMDPMOD & 0x0100;
   c->msbon = cmd->CMDPMOD & (1 << 15);
   c->cc = cmd->CMDPMOD & 0x7;
   c->interlace = vdp1interlace;
   c->dil = 0;
   if (vdp1interlace == 2)
      c->dil = ((regs->FBCR >> 2) & 1) ? 1 : 2;
   // Every pixel of the line lies in the box of its two ends. Unless the user clipping is in "outside" mode
   // the visible area is a rectangle, so two visible ends mean no pixel is clipped.
   c->noclip = 0;
   if (!((cmd->CMDPMOD & 0x0400) && (((cmd->CMDPMOD >> 9) & 0x3) == 0x3)))
      c->noclip = !IsClipped(x1, y1, regs, cmd) && !IsClipped(x2, y2, regs, cmd);
   c->texturestep = texturestep;
   c->row_lo = v1_row_lo[V1T(regs)];
   c->row_hi = v1_row_hi[V1T(regs)];
   c->track = vidsoft_vdp1_fast >= 2;
   c->tfast = c->track && texturestep >= 0.0 && texturestep <= 1024.0;
   c->di = 0.0;
   c->tcs = 0;
   c->tnext = 1.0;
   c->glo[0] = c->glo[1] = c->glo[2] = c->ghi[0] = c->ghi[1] = c->ghi[2] = 0.0;
   c->xredstep = xredstep;
   c->xgreenstep = xgreenstep;
   c->xbluestep = xbluestep;
   c->stepnz = !(xredstep == 0.0 && xgreenstep == 0.0 && xbluestep == 0.0);
   c->endcodesdetected = 0;
   c->previousStep = 123456789;
   return 1;
}
