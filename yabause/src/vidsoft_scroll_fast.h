/*  Scroll layer line loop of the port (VIDSOFT_FAST, vidsoft_scroll_fast): Vdp2ScrollLineCN draws a line of a
    cell layer in one go. Used by Vdp2DrawScroll.

    Not a header to share: it is a part of vidsoft.c, included there once at the place where its code
    belongs, so the loops stay in one translation unit with their callers.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
// scroll_fast=4: the value stored for a dot of a palette pattern depends only on its colour RAM entry and on
// layer state that is constant along a line (alpha, special colour calculation mode, colour offset). val[a][n]
// holds it for colour RAM entry n; a = colour calculation applies to the cell. Entries are filled on first use
// and forgotten (gen) when that state changes or a new layer pass starts. One cache per layer pass, on its stack.
struct ScrollPixCache {
   u32 gen;
   int alpha, mode, cor, cog, cob, colormode;
   u32 FASTCALL (*post)(void *, u32);
   u32 stamp[2][2048];
   u32 val[2][2048];
};

static u32 ScrollPixFill(struct ScrollPixCache * pc, vdp2draw_struct * info, u8 * color_ram, int a, u32 addr)
{
   const u32 color = Vdp2ColorRamGetColor(addr, color_ram);
   u8 alpha = 0x3F;
   u32 pixel;
   // GetAlpha for special colour calculation modes 0, 1 and 3 (mode 2 looks at the dot and is not cached)
   if (a && !((info->specialcolormode == 3) && ((color & 0x80000000) == 0)))
      alpha = info->alpha;
   pixel = COLSAT2YAB32(alpha, color);
   pixel = (info->PostPixelFetchCalc == &DoColorOffset) ? DoColorOffset(info, pixel) : info->PostPixelFetchCalc(info, pixel);
   pc->val[a][addr & 0x7FF] = pixel;
   pc->stamp[a][addr & 0x7FF] = pc->gen;
   vidsoft_scroll4_stats[1]++;
   return pixel;
}

// One line of a scroll layer when nothing has to be tested per pixel (no window on the layer or on colour
// calculation, no zoom, normal VRAM cycle pattern): the same steps as the pixel loop of Vdp2DrawScroll, in the
// same order, with the colour depth known at compile time and the pixel stored straight into the layer row.
static INLINE void Vdp2ScrollLineCN(const int colornumber, vdp2draw_struct *info, screeninfo_struct *sinfo, Vdp2* regs, u8* ram, u8* color_ram,
                                    const int Y, const int linescrollx, const int * mosaic_x, const int output_y, const int color_calc, struct ScrollPixCache * pc)
{
   struct PixelData * row = TitanLayerRow(info->titan_which_layer, output_y);
   const int isbitmap = info->isbitmap;
   const int xbase = info->x;
   const int xmask = sinfo->xmask;
   const int special_priority = (info->specialprimode == 2);
   const int color_offset = (info->PostPixelFetchCalc == &DoColorOffset);
   const int width = vdp2width;
   // 8x8 cells of 4 or 8 bit pixels with transparency and no mosaic: a pattern row of zeroes draws nothing
   const int runskip = (vidsoft_scroll_fast >= 3) && !isbitmap && info->patternwh == 1 && info->cellw == 8 &&
      info->transparencyenable && (colornumber == 0 || colornumber == 1) && info->mosaicxmask == 1;
   // cell runs: 4 or 8 bit dots, no mosaic, nothing that looks at the dot besides its colour. A 16x16 cell is four
   // 8x8 characters and Vdp2MapCalcXY returns the place in one of them: a run is 8 dots in both cell sizes.
   const int cellrun = (vidsoft_scroll_fast >= 4) && pc && !isbitmap && info->cellw == 8 &&   /* 8x8 and 16x16 cells: runs of 8 dots */
      (colornumber == 0 || colornumber == 1) && info->mosaicxmask == 1 && !special_priority && info->specialcolormode != 2;
   const u32 dotmask = (colornumber == 0) ? 0xF : 0xFF;
   if (!cellrun)   // statistics: why this fast line is not drawn in cell runs
   {
      if (isbitmap) vidsoft_scroll4_why[0]++;
      else if (info->cellw != 8) vidsoft_scroll4_why[1]++;
      else if (colornumber > 1) vidsoft_scroll4_why[2]++;
      else if (info->mosaicxmask != 1) vidsoft_scroll4_why[3]++;
      else if (special_priority) vidsoft_scroll4_why[4]++;
      else vidsoft_scroll4_why[5]++;
   }

   if (cellrun && (pc->gen == 0 || pc->alpha != info->alpha || pc->mode != info->specialcolormode || pc->cor != info->cor ||
       pc->cog != info->cog || pc->cob != info->cob || pc->colormode != Vdp2Internal.ColorMode ||
       pc->post != info->PostPixelFetchCalc))
   {
      pc->alpha = info->alpha; pc->mode = info->specialcolormode;
      pc->cor = info->cor; pc->cog = info->cog; pc->cob = info->cob;
      pc->colormode = Vdp2Internal.ColorMode; pc->post = info->PostPixelFetchCalc;
      pc->gen++;
   }
   int i;

   for (i = 0; i < width; i++)
   {
      u32 color, dot, pixel;
      int priority;
      u8 alpha;
      int x = (xbase + mosaic_x[i]) & xmask;
      int y = Y;

      if (linescrollx) {
         x += linescrollx;
         x &= 0x3FF;
      }
      const int xm = x;   // position in the plane: the low 3 bits are the place in the cell
      if (!isbitmap)
         Vdp2MapCalcXY(info, &x, &y, sinfo, regs, ram, 0);
      if (cellrun)
      {
         // i is the first dot of this cell on the line: x, y are its place in the cell (flips applied) and the
         // pattern state in info is the cell's. The other dots of the cell row follow without another lookup.
         int n = 8 - (xm & 7);
         const int step = (info->flipfunction & 1) ? -1 : 1;
         const int a = color_calc && !((info->specialcolormode == 1) && ((info->specialcolorfunction & 1) == 0));
         const int priority = info->priority;
         const u32 palbase = info->coloroffset;
         const u32 paladdr = info->paladdr;
         const int transparent0 = info->transparencyenable;
         const u32 rowaddr = info->charaddr + y * ((colornumber == 0) ? 4 : 8);   // 4-bit dots: two per byte
         const u32 gen = pc->gen;
         struct PixelData t;
         int k;

         if (n > width - i)
            n = width - i;
         vidsoft_scroll4_stats[0] += n;
         if (priority != 0)
         {
            t.pixel = 0;
            t.priority = priority;
            t.linescreen = info->linescreen;
            t.shadow_enabled = info->titan_shadow_enabled;
            t.shadow_type = info->titan_shadow_type;
            for (k = 0; k < n; k++, x += step)
            {
               u32 d, addr;
               if (colornumber == 0)
               {
                  d = T1ReadByte(ram, (rowaddr + (x >> 1)) & 0x7FFFF);
                  if (!(x & 0x1)) d >>= 4;
               }
               else
                  d = T1ReadByte(ram, (rowaddr + x) & 0x7FFFF);
               d &= dotmask;
               if (!d && transparent0)
                  continue;
               addr = palbase + (paladdr | d);
               t.pixel = (pc->stamp[a][addr & 0x7FF] == gen) ? pc->val[a][addr & 0x7FF] : ScrollPixFill(pc, info, color_ram, a, addr);
               row[i + k] = t;
            }
         }
         i += n - 1;
         continue;
      }
      if (runskip && ((xm & 7) == 0 || i == 0))
      {
         // y is the row inside the cell now (after a vertical flip); the horizontal flip only reorders it
         u32 z;
         if (colornumber == 0)
         {
            const int b = info->charaddr + y * 4;
            z = T1ReadByte(ram, b & 0x7FFFF) | T1ReadByte(ram, (b + 1) & 0x7FFFF) |
                T1ReadByte(ram, (b + 2) & 0x7FFFF) | T1ReadByte(ram, (b + 3) & 0x7FFFF);
         }
         else
         {
            const int b = info->charaddr + y * 8;
            z = T1ReadByte(ram, b & 0x7FFFF) | T1ReadByte(ram, (b + 1) & 0x7FFFF) |
                T1ReadByte(ram, (b + 2) & 0x7FFFF) | T1ReadByte(ram, (b + 3) & 0x7FFFF) |
                T1ReadByte(ram, (b + 4) & 0x7FFFF) | T1ReadByte(ram, (b + 5) & 0x7FFFF) |
                T1ReadByte(ram, (b + 6) & 0x7FFFF) | T1ReadByte(ram, (b + 7) & 0x7FFFF);
         }
         if (!z)
         {
            i += 7 - (xm & 7);   // the rest of this cell on this line
            continue;
         }
      }

      if (!Vdp2FetchPixelCN(colornumber, info, x, y, &color, &dot, ram, info->charaddr, info->paladdr, color_ram))
         continue;

      priority = info->priority;   // the pattern lookup can change it: read it per pixel
      if (special_priority)
      {
         priority = info->priority & 0xE;
         if (info->specialfunction & 1)
         {
            if (PixelIsSpecialPriority(info->specialcode, dot))
               priority |= 1;
         }
      }

      alpha = color_calc ? GetAlpha(info, color, dot) : 0x3F;
      pixel = COLSAT2YAB32(alpha, color);
      pixel = color_offset ? DoColorOffset(info, pixel) : info->PostPixelFetchCalc(info, pixel);

      if (priority == 0)
         continue;
      row[i].pixel = pixel;
      row[i].priority = priority;
      row[i].linescreen = info->linescreen;
      row[i].shadow_enabled = info->titan_shadow_enabled;
      row[i].shadow_type = info->titan_shadow_type;
   }
}

//////////////////////////////////////////////////////////////////////////////
