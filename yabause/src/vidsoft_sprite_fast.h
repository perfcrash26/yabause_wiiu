/*  Sprite layer line loop of the port: what the layer stores for a frame buffer value comes from a table
    (VIDSOFT_FAST, vidsoft_sprite_fast). Used by VidsoftDrawSprite.

    Not a header to share: it is a part of vidsoft.c, included there once at the place where its code
    belongs, so the loops stay in one translation unit with their callers.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
// sprite_fast: what the sprite layer stores for one 16-bit frame buffer value, when it does not depend on the
// screen position. priority 0 = nothing is stored. Filled on first use; gen changes when the state it was
// computed from may have changed (every pass, and when the colour offset changes between lines).
PORT_SWITCH_DEF(vidsoft_sprite_fast);
u32 vidsoft_sprite_stats[2];   // lines through the table / lines through the pixel loop (statistics only)
struct SpriteEnt { u32 value; u8 priority; u8 shadow; u16 gen; };
static struct SpriteEnt sprite_tab[0x10000];
static u16 sprite_gen;
struct SpriteCtx {
   int colormode, SPCCCS, SPCCN, spritetype, cccalc, ccctl;
   u32 coloroffset;
   u8 * prioritytable, * colorcalctable, * color_ram;
   vdp2draw_struct * info;
};

// The 16-bit branch of the pixel loop in VidsoftDrawSprite for a non-zero frame buffer value, with the sprite
// window off and both window tests constant (cccalc = colour calculation window open and CCCTL bit 6).
static void SpriteResolve16(const struct SpriteCtx * c, u16 pixel, struct SpriteEnt * e)
{
   vdp2draw_struct * info = c->info;
   e->priority = 0;
   e->shadow = 0;
   e->value = 0;
   if (pixel & 0x8000 && c->colormode)
   {
      u8 alpha = 0x3F;
      if (c->cccalc)
      {
         switch (c->SPCCCS) {
         case 0:
            if (c->prioritytable[0] <= c->SPCCN)
            {
               alpha = c->colorcalctable[0];
               if (c->ccctl & 0x300) alpha |= 0x80;
            }
            break;
         case 1:
            if (c->prioritytable[0] == c->SPCCN)
            {
               alpha = c->colorcalctable[0];
               if (c->ccctl & 0x300) alpha |= 0x80;
            }
            break;
         case 2:
            if (c->prioritytable[0] >= c->SPCCN)
            {
               alpha = c->colorcalctable[0];
               if (c->ccctl & 0x300) alpha |= 0x80;
            }
            break;
         case 3:
            alpha = c->colorcalctable[0];
            if (c->ccctl & 0x300) alpha |= 0x80;
            break;
         }
      }
      // (the sprite window is off here: types 2-7 draw 0x8000 too)
      if (pixel != 0x8000 || c->spritetype < 8)
      {
         e->priority = c->prioritytable[0];
         e->value = info->PostPixelFetchCalc(info, COLSAT2YAB16(alpha, pixel));
      }
   }
   else
   {
      spritepixelinfo_struct spi;
      u8 alpha = 0x3F;
      u32 dot;
      Vdp1GetSpritePixelInfo(c->spritetype, &pixel, &spi);
      if (spi.normalshadow)
      {
         e->shadow = TITAN_NORMAL_SHADOW;
         e->priority = c->prioritytable[spi.priority];
         e->value = COLSAT2YAB16(0x3f, 0);
         return;
      }
      dot = Vdp2ColorRamGetColor(c->coloroffset + pixel, c->color_ram);
      if (c->cccalc)
      {
         int transparent = 0;
         switch (c->SPCCCS) {
         case 0:
            if (c->prioritytable[spi.priority] <= c->SPCCN)
               transparent = 1;
            break;
         case 1:
            if (c->prioritytable[spi.priority] == c->SPCCN)
               transparent = 1;
            break;
         case 2:
            if (c->prioritytable[spi.priority] >= c->SPCCN)
               transparent = 1;
            break;
         case 3:
            if (dot & 0x80000000)
               transparent = 1;
            break;
         }
         if (c->ccctl & 0x200) {
            alpha = c->colorcalctable[spi.colorcalc];
            if (transparent) alpha |= 0x80;
         }
         else if (transparent) {
            alpha = c->colorcalctable[spi.colorcalc];
            if (c->ccctl & 0x100) alpha |= 0x80;
         }
      }
      if (spi.msbshadow)
      {
         e->shadow = TITAN_MSB_SHADOW;
         if (pixel == 0)
         {
            e->priority = c->prioritytable[spi.priority];
            e->value = info->PostPixelFetchCalc(info, COLSAT2YAB32(alpha, 0));
            return;
         }
      }
      e->priority = c->prioritytable[spi.priority];
      e->value = info->PostPixelFetchCalc(info, COLSAT2YAB32(alpha, dot));
   }
}
