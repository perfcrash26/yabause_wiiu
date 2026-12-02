/*  Copyright 2012 Guillaume Duhamel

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

#include <stdio.h>
#include "titan.h"
#include "../vidshared.h"
#include "../vidsoft.h"
#include "../threads.h"

#include <stdlib.h>
#include <string.h>

/* private */
typedef u32 (*TitanBlendFunc)(u32 top, u32 bottom);
typedef int FASTCALL (*TitanTransFunc)(u32 pixel);
void TitanRenderLines(pixel_t * dispbuffer, int start_line, int end_line);
extern int vdp2_interlace;

int vidsoft_num_priority_threads = 0;

/* Frame clear of the layer buffers. Bits: 1 = clear with dcbz (Wii U), 2 = skip a layer that was not drawn since
 * its last clear, 4 = clear a layer on the thread that is about to draw it (vidsoft.c). 0 = the original clear. */
PORT_SWITCH_DEF(titan_t1_clear);
static int tt_set;                 /* layer buffer set the video core writes to (see TitanRenderPrepare) */
/* frame reuse: back screen buffer of the last composite, set flipped by it, and whether there was one */
static int tt_last_bs, tt_flipped, tt_last_valid;
static u8 titan_layer_dirty2[2][6] = { { 1, 1, 1, 1, 1, 1 }, { 1, 1, 1, 1, 1, 1 } };
static u32 titan_layer_clean2[2][6];
#define titan_layer_dirty titan_layer_dirty2[tt_set]
#define titan_layer_clean titan_layer_clean2[tt_set]
/* titan_layer_clean: bytes from the start of the buffer known to be zero */
u32 titan_t1_stats[6][2];           /* per layer: clears done, clears skipped */

static struct TitanContext {
   int inited;
   struct PixelData * vdp2framebuffer[6];
   u32 * linescreen[4];
   int vdp2width;
   int vdp2height;
   TitanBlendFunc blend;
   TitanTransFunc trans;
   struct PixelData * backscreen;
   int layer_priority[6];
} tt_context = {
   0,
   { NULL, NULL, NULL, NULL, NULL, NULL },
   { NULL, NULL, NULL, NULL },
   320,
   224,
   NULL,NULL,NULL
};

// The compositor reads through tt_r. Normally that is tt_context itself. With TitanRenderPrepare the emulation
// thread hands a frame over: tt_render is a copy of the context (with the layer and back screen buffers that
// were just filled), and tt_context moves to the second set of buffers, so the next frame can be drawn while
// this one is composited on another thread.
static struct TitanContext tt_render;
static struct TitanContext * tt_r = &tt_context;
static struct PixelData * tt_layers[2][6];
static struct PixelData * tt_back[2];
static u32 * tt_render_linescreen[4];
static int tr_interlace, tr_odd_frame, tr_sprite_window, tr_simplified;
// Compositor fast path: 1 = look only at the layers drawn this frame, one pass per pixel. 0 = original search.
// 2 = 1 with the per-line work (row pointers, back screen colour) taken out of the pixel loop.
PORT_SWITCH_DEF(titan_fast);
static int tr_active[6], tr_nactive;   /* layers with something drawn, highest layer number first */
extern int vdp2_is_odd_frame;

struct
{
   volatile int need_draw[5];
   volatile int draw_finished[5];
   struct
   {
      volatile int start;
      volatile int end;
   }lines[5];

   pixel_t * dispbuffer;
   int use_simplified;
}priority_thread_context;

#if defined WORDS_BIGENDIAN
#ifdef USE_RGB_555
static INLINE u32 TitanFixAlpha(u32 pixel) { return (((pixel >> 27) & 0x1F) | ((pixel >> 14) & 0x7C0) | (pixel >> 1) & 0xF8); }
#elif USE_RGB_565
/* big-endian pixels are R<<24 | G<<16 | B<<8 | alpha: red on top, 5 bits of green, as the little-endian build */
static INLINE u32 TitanFixAlpha(u32 pixel) { return (((pixel >> 16) & 0xF800) | ((pixel >> 13) & 0x7C0) | ((pixel >> 11) & 0x1F)); }
#else
static INLINE u32 TitanFixAlpha(u32 pixel) { return ((((pixel & 0x3F) << 2) + 0x03) | (pixel & 0xFFFFFF00)); }
#endif

static INLINE u8 TitanGetAlpha(u32 pixel) { return pixel & 0x3F; }
static INLINE u8 TitanGetRed(u32 pixel) { return (pixel >> 8) & 0xFF; }
static INLINE u8 TitanGetGreen(u32 pixel) { return (pixel >> 16) & 0xFF; }
static INLINE u8 TitanGetBlue(u32 pixel) { return (pixel >> 24) & 0xFF; }
static INLINE u32 TitanCreatePixel(u8 alpha, u8 red, u8 green, u8 blue) { return alpha | (red << 8) | (green << 16) | (blue << 24); }
/* the alpha byte is the low byte here: its top bit, the colour bits and a black pixel of alpha 0x20 */
#define TITAN_TRANS_BIT 0x00000080
#define TITAN_COLOR_MASK 0xFFFFFF00
#define TITAN_SHADOW_PIXEL 0x00000020
#else
#ifdef USE_RGB_555
static INLINE u32 TitanFixAlpha(u32 pixel) { return (((pixel << 7) & 0x7C00) | ((pixel >> 6) & 0x3C0) | ((pixel >> 19) & 0x1F)); }
#elif USE_RGB_565
static INLINE u32 TitanFixAlpha(u32 pixel) { return (((pixel << 8) & 0xF800) | ((pixel >> 5) & 0x7C0) | ((pixel >> 19) & 0x1F)); }
#else
static INLINE u32 TitanFixAlpha(u32 pixel) { return ((((pixel & 0x3F000000) << 2) + 0x03000000) | (pixel & 0x00FFFFFF)); }
#endif

static INLINE u8 TitanGetAlpha(u32 pixel) { return (pixel >> 24) & 0x3F; }
static INLINE u8 TitanGetRed(u32 pixel) { return (pixel >> 16) & 0xFF; }
static INLINE u8 TitanGetGreen(u32 pixel) { return (pixel >> 8) & 0xFF; }
static INLINE u8 TitanGetBlue(u32 pixel) { return pixel & 0xFF; }
static INLINE u32 TitanCreatePixel(u8 alpha, u8 red, u8 green, u8 blue) { return (alpha << 24) | (red << 16) | (green << 8) | blue; }
#define TITAN_TRANS_BIT 0x80000000
#define TITAN_COLOR_MASK 0x00FFFFFF
#define TITAN_SHADOW_PIXEL 0x20000000
#endif


static void TitanInterlaceInfo(int * start_line, int * line_increment)
{
   *start_line = (tr_interlace && tr_odd_frame) ? 1 : 0;
   *line_increment = tr_interlace ? 2 : 1;
}

void set_layer_y(const int start_line, int * layer_y)
{
   if (tr_interlace)
      *layer_y = start_line / 2;
   else
      *layer_y = start_line;
}

void TitanRenderLinesSimplified(pixel_t * dispbuffer, int start_line, int end_line)
{
   int x, y, i, layer, j, layer_y;
   int line_increment, interlace_line;
   int sorted_layers[8] = { 0 };
   int num_layers = 0;

   if (!tt_r->inited || (!tt_r->trans))
   {
      return;
   }

   TitanInterlaceInfo(&interlace_line, &line_increment);

   //pre-sort the layers so it doesn't have to be done per-pixel
   for (i = 7; i >= 0; i--)
   {
      for (layer = TITAN_RBG0; layer >= 0; layer--)
      {
         if (tt_r->layer_priority[layer] > 0 && tt_r->layer_priority[layer] == i)
            sorted_layers[num_layers++] = layer;
      }
   }

   //last layer is always the back screen
   sorted_layers[num_layers++] = TITAN_BACK;

   set_layer_y(start_line, &layer_y);

   if (titan_fast >= 2)
   {
      const int width = tt_r->vdp2width;
      const int num_bg = num_layers - 1;   /* the last entry is the back screen */

      for (y = start_line + interlace_line; y < end_line; y += line_increment)
      {
         const int base = layer_y * width;
         const struct PixelData * sprow = tt_r->vdp2framebuffer[TITAN_SPRITE] + base;
         const struct PixelData * rows[8];
         int prios[8];
         const u32 backpix = TitanFixAlpha(tt_r->backscreen[y].pixel);
         pixel_t * out = dispbuffer + (y * width);

         for (j = 0; j < num_bg; j++)
         {
            rows[j] = tt_r->vdp2framebuffer[sorted_layers[j]] + base;
            prios[j] = tt_r->layer_priority[sorted_layers[j]];
         }

         for (x = 0; x < width; x++)
         {
            const u32 sp = sprow[x].pixel;
            const int sp_priority = sprow[x].priority;
            u32 res = 0;

            for (j = 0; ; j++)
            {
               if (j == num_bg)
               {
                  res = sp ? TitanFixAlpha(sp) : backpix;
                  break;
               }
               if (sp_priority >= prios[j])
               {
                  if (sp)
                  {
                     res = TitanFixAlpha(sp);
                     break;
                  }
               }
               else
               {
                  const u32 bg = rows[j][x].pixel;
                  if (bg)
                  {
                     res = TitanFixAlpha(bg);
                     break;
                  }
               }
            }
            out[x] = res;
         }
         layer_y++;
      }
      return;
   }

   for (y = start_line + interlace_line; y < end_line; y += line_increment)
   {
      for (x = 0; x < tt_r->vdp2width; x++)
      {
         int layer_pos = (layer_y * tt_r->vdp2width) + x;
         i = (y * tt_r->vdp2width) + x;

         dispbuffer[i] = 0;

         for (j = 0; j < num_layers; j++)
         {
            struct PixelData sprite = tt_r->vdp2framebuffer[TITAN_SPRITE][layer_pos];

            int bg_layer = sorted_layers[j];

            //if the top layer is the back screen
            if (bg_layer == TITAN_BACK)
            {
               //use a sprite pixel if it is not transparent
               if (sprite.pixel)
               {
                  dispbuffer[i] = TitanFixAlpha(sprite.pixel);
                  break;
               }
               else
               {
                  //otherwise use the back screen pixel
                  dispbuffer[i] = TitanFixAlpha(tt_r->backscreen[y].pixel);
                  break;
               }
            }
            //if the top layer is a sprite pixel
            else if (sprite.priority >= tt_r->layer_priority[bg_layer])
            {
               //use the sprite pixel if it is not transparent
               if (sprite.pixel)
               {
                  dispbuffer[i] = TitanFixAlpha(sprite.pixel);
                  break;
               }
            }
            else
            {
               //use the bg layer if it is not covered with a sprite pixel and not transparent
               if (tt_r->vdp2framebuffer[bg_layer][layer_pos].pixel)
               {
                  dispbuffer[i] = TitanFixAlpha(tt_r->vdp2framebuffer[bg_layer][layer_pos].pixel);
                  break;
               }
            }
         }
      }
      layer_y++;
   }
}

void TitanRenderSimplifiedCheck(pixel_t * buf, int start, int end, int can_use_simplified_rendering)
{
   if (can_use_simplified_rendering)
      TitanRenderLinesSimplified(buf, start, end);
   else
      TitanRenderLines(buf, start, end);
}

#define DECLARE_PRIORITY_THREAD(FUNC_NAME, THREAD_NUMBER) \
void FUNC_NAME(void* data) \
{ \
   for (;;) \
   { \
      if (YabFlagGet(&priority_thread_context.need_draw[THREAD_NUMBER])) \
      { \
         YabFlagSet(&priority_thread_context.need_draw[THREAD_NUMBER], 0); \
         TitanRenderSimplifiedCheck(priority_thread_context.dispbuffer, priority_thread_context.lines[THREAD_NUMBER].start, priority_thread_context.lines[THREAD_NUMBER].end, priority_thread_context.use_simplified); \
         YabFlagSet(&priority_thread_context.draw_finished[THREAD_NUMBER], 1); \
      } \
      YabThreadSleep(); \
   } \
}

DECLARE_PRIORITY_THREAD(VidsoftPriorityThread0, 0);
DECLARE_PRIORITY_THREAD(VidsoftPriorityThread1, 1);
DECLARE_PRIORITY_THREAD(VidsoftPriorityThread2, 2);
DECLARE_PRIORITY_THREAD(VidsoftPriorityThread3, 3);
DECLARE_PRIORITY_THREAD(VidsoftPriorityThread4, 4);

static u32 TitanBlendPixelsTop(u32 top, u32 bottom)
{
   u8 alpha, ralpha, tr, tg, tb, br, bg, bb;

   alpha = (TitanGetAlpha(top) << 2) + 3;
   ralpha = 0xFF - alpha;

   tr = (TitanGetRed(top) * alpha) / 0xFF;
   tg = (TitanGetGreen(top) * alpha) / 0xFF;
   tb = (TitanGetBlue(top) * alpha) / 0xFF;

   br = (TitanGetRed(bottom) * ralpha) / 0xFF;
   bg = (TitanGetGreen(bottom) * ralpha) / 0xFF;
   bb = (TitanGetBlue(bottom) * ralpha) / 0xFF;

   return TitanCreatePixel(0x3F, tr + br, tg + bg, tb + bb);
}

static u32 TitanBlendPixelsBottom(u32 top, u32 bottom)
{
   u8 alpha, ralpha, tr, tg, tb, br, bg, bb;

   if ((top & TITAN_TRANS_BIT) == 0) return top;

   alpha = (TitanGetAlpha(bottom) << 2) + 3;
   ralpha = 0xFF - alpha;

   tr = (TitanGetRed(top) * alpha) / 0xFF;
   tg = (TitanGetGreen(top) * alpha) / 0xFF;
   tb = (TitanGetBlue(top) * alpha) / 0xFF;

   br = (TitanGetRed(bottom) * ralpha) / 0xFF;
   bg = (TitanGetGreen(bottom) * ralpha) / 0xFF;
   bb = (TitanGetBlue(bottom) * ralpha) / 0xFF;

   return TitanCreatePixel(TitanGetAlpha(top), tr + br, tg + bg, tb + bb);
}

static u32 TitanBlendPixelsAdd(u32 top, u32 bottom)
{
   u32 r, g, b;

   r = TitanGetRed(top) + TitanGetRed(bottom);
   if (r > 0xFF) r = 0xFF;

   g = TitanGetGreen(top) + TitanGetGreen(bottom);
   if (g > 0xFF) g = 0xFF;

   b = TitanGetBlue(top) + TitanGetBlue(bottom);
   if (b > 0xFF) b = 0xFF;

   return TitanCreatePixel(0x3F, r, g, b);
}

static INLINE int FASTCALL TitanTransAlpha(u32 pixel)
{
   return TitanGetAlpha(pixel) < 0x3F;
}

static INLINE int FASTCALL TitanTransBit(u32 pixel)
{
   return pixel & TITAN_TRANS_BIT;
}

static INLINE u32 TitanDigFinish(struct PixelData * pixel_stack, int y);

static u32 TitanDigPixel(int pos, int y)
{
   struct PixelData pixel_stack[2] = { 0 };

   int pixel_stack_pos = 0;

   int priority;

   if (titan_fast)
   {
      // same order as the search below: priority first (7..1), then layer number (sprite layer first)
      const struct PixelData * top = NULL, * second = NULL;
      int ktop = 0, ksecond = 0, n;

      for (n = 0; n < tr_nactive; n++)
      {
         int which_layer = tr_active[n];
         const struct PixelData * p = &tt_r->vdp2framebuffer[which_layer][pos];
         int k;

         if (p->priority == 0 || p->priority > 7)
            continue;
         k = (p->priority << 3) | which_layer;
         if (k > ktop)
         {
            second = top; ksecond = ktop;
            top = p; ktop = k;
         }
         else if (k > ksecond)
         {
            second = p; ksecond = k;
         }
      }
      if (top)
         pixel_stack[pixel_stack_pos++] = *top;
      if (second)
      {
         pixel_stack[pixel_stack_pos++] = *second;
         goto finished;
      }
   }
   else
   //sort the pixels from highest to lowest priority
   for (priority = 7; priority > 0; priority--)
   {
      int which_layer;

      for (which_layer = TITAN_SPRITE; which_layer >= 0; which_layer--)
      {
         if (tt_r->vdp2framebuffer[which_layer][pos].priority == priority)
         {
            pixel_stack[pixel_stack_pos] = tt_r->vdp2framebuffer[which_layer][pos];
            pixel_stack_pos++;

            if (pixel_stack_pos == 2)
               goto finished;//backscreen is unnecessary in this case
         }
      }
   }

   pixel_stack[pixel_stack_pos] = tt_r->backscreen[pos];

finished:
   return TitanDigFinish(pixel_stack, y);
}

// pixel_stack: the top two pixels of a dot (or the back screen), top first
static INLINE u32 TitanDigFinish(struct PixelData * pixel_stack, int y)
{
   if (pixel_stack[0].linescreen)
   {
      pixel_stack[0].pixel = tt_r->blend(pixel_stack[0].pixel, tt_r->linescreen[pixel_stack[0].linescreen][y]);
   }

   if ((pixel_stack[0].shadow_type == TITAN_MSB_SHADOW) && ((pixel_stack[0].pixel & TITAN_COLOR_MASK) == 0))
   {
      //transparent sprite shadow
      if (pixel_stack[1].shadow_enabled)
      {
         pixel_stack[0].pixel = TitanBlendPixelsTop(TITAN_SHADOW_PIXEL, pixel_stack[1].pixel);
      }
      else
      {
         pixel_stack[0].pixel = pixel_stack[1].pixel;
      }
   }
   else if (pixel_stack[0].shadow_type == TITAN_MSB_SHADOW && ((pixel_stack[0].pixel & TITAN_COLOR_MASK) != 0))
   {
      if (tt_r->trans(pixel_stack[0].pixel))
      {
         u32 bottom = pixel_stack[1].pixel;
         pixel_stack[0].pixel = tt_r->blend(pixel_stack[0].pixel, bottom);
      }

      //sprite self-shadowing, only if sprite window is not enabled
      if (!tr_sprite_window)
         pixel_stack[0].pixel = TitanBlendPixelsTop(TITAN_SHADOW_PIXEL, pixel_stack[0].pixel);
   }
   else if (pixel_stack[0].shadow_type == TITAN_NORMAL_SHADOW)
   {
      if (pixel_stack[1].shadow_enabled)
      {
         pixel_stack[0].pixel = TitanBlendPixelsTop(TITAN_SHADOW_PIXEL, pixel_stack[1].pixel);
      }
      else
      {
         pixel_stack[0].pixel = pixel_stack[1].pixel;
      }
   }
   else
   {
      if (tt_r->trans(pixel_stack[0].pixel))
      {
         u32 bottom = pixel_stack[1].pixel;
         pixel_stack[0].pixel = tt_r->blend(pixel_stack[0].pixel, bottom);
      }
   }

   return pixel_stack[0].pixel;
}

#include "titan_clear.h"

/* public */
int TitanInit()
{
   int i;

   if (! tt_context.inited)
   {
      for(i = 0;i < 6;i++)
      {
         int k;
         for (k = 0; k < 2; k++)
            if ((tt_layers[k][i] = (struct PixelData *)TitanAllocLayer(sizeof(struct PixelData) * 704 * 256)) == NULL)
               return -1;
         tt_context.vdp2framebuffer[i] = tt_layers[0][i];
      }
      tt_set = 0;

      /* linescreen 0 is not initialized as it's not used... */
      for(i = 1;i < 4;i++)
      {
         if ((tt_context.linescreen[i] = (u32 *)calloc(sizeof(u32), 512)) == NULL)
            return -1;
         if ((tt_render_linescreen[i] = (u32 *)calloc(sizeof(u32), 512)) == NULL)
            return -1;
      }

      if ((tt_back[0] = (struct PixelData  *)calloc(sizeof(struct PixelData), 704 * 512)) == NULL)
         return -1;
      if ((tt_back[1] = (struct PixelData  *)calloc(sizeof(struct PixelData), 704 * 512)) == NULL)
         return -1;
      tt_context.backscreen = tt_back[0];

      for (i = 0; i < 5; i++)
      {
         YabFlagSet(&priority_thread_context.draw_finished[i], 1);
         YabFlagSet(&priority_thread_context.need_draw[i], 0);
      }

      YabThreadStart(YAB_THREAD_VIDSOFT_PRIORITY_0, VidsoftPriorityThread0, NULL);
      YabThreadStart(YAB_THREAD_VIDSOFT_PRIORITY_1, VidsoftPriorityThread1, NULL);
      YabThreadStart(YAB_THREAD_VIDSOFT_PRIORITY_2, VidsoftPriorityThread2, NULL);
      YabThreadStart(YAB_THREAD_VIDSOFT_PRIORITY_3, VidsoftPriorityThread3, NULL);
      YabThreadStart(YAB_THREAD_VIDSOFT_PRIORITY_4, VidsoftPriorityThread4, NULL);

      tt_context.inited = 1;
   }

   tt_r = &tt_context;
   tt_flipped = tt_last_valid = 0;
   for(i = 0;i < 6;i++)
   {
      int k;
      for (k = 0; k < 2; k++)
      {
         memset(tt_layers[k][i], 0, sizeof(u32) * 704 * 256);
         titan_layer_dirty2[k][i] = 1;
         titan_layer_clean2[k][i] = 0;
      }
   }

   for(i = 1;i < 4;i++)
      memset(tt_context.linescreen[i], 0, sizeof(u32) * 512);

   return 0;
}

// A layer is drawn by one thread at a time, and the hand-off flags order that thread and the emulation thread,
// so the per-layer state below needs no lock.
void TitanTouchLayer(int layer)
{
   titan_layer_dirty[layer] = 1;
}

void TitanEraseLayer(int layer)
{
   int height = tt_context.vdp2height;
   u32 size;

   if (vdp2_interlace)
      height /= 2;
   size = sizeof(struct PixelData) * tt_context.vdp2width * height;

   if ((titan_t1_clear & 2) && !titan_layer_dirty[layer] && titan_layer_clean[layer] >= size)
   {
      titan_t1_stats[layer][1]++;
      return;
   }
   titan_t1_stats[layer][0]++;

   TitanClear(tt_context.vdp2framebuffer[layer], size);
   titan_layer_dirty[layer] = 0;
   titan_layer_clean[layer] = size;
}

void TitanErase()
{
   int i = 0;

   for (i = 0; i < 6; i++)
      TitanEraseLayer(i);
}

int TitanDeInit()
{
   int i;

   for(i = 0;i < 6;i++)
   {
      free(tt_layers[0][i]);
      free(tt_layers[1][i]);
   }

   for(i = 1;i < 4;i++)
      free(tt_context.linescreen[i]);

   return 0;
}

void TitanSetResolution(int width, int height)
{
   tt_context.vdp2width = width;
   tt_context.vdp2height = height;
}

void TitanGetResolution(int * width, int * height)
{
   *width = tt_context.vdp2width;
   *height = tt_context.vdp2height;
}

void TitanSetBlendingMode(int blend_mode)
{
   if (blend_mode == TITAN_BLEND_BOTTOM)
   {
      tt_context.blend = TitanBlendPixelsBottom;
      tt_context.trans = TitanTransBit;
   }
   else if (blend_mode == TITAN_BLEND_ADD)
   {
      tt_context.blend = TitanBlendPixelsAdd;
      tt_context.trans = TitanTransBit;
   }
   else
   {
      tt_context.blend = TitanBlendPixelsTop;
      tt_context.trans = TitanTransAlpha;
   }
}

// Back screen cache: the colour each line of each buffer set was last filled with (colour + 1, 0 = unknown),
// valid for the width in tt_back_width. A line that already holds the colour is not filled again.
static u32 tt_back_color[2][512];
static int tt_back_width[2];
static int tt_bs;        /* back screen buffer being filled; moves at every composite, apart from the layer sets */
PORT_SWITCH_DEF(titan_back_cache);

void TitanPutBackHLine(s32 y, u32 color)
{
   struct PixelData* buffer = &tt_context.backscreen[(y * tt_context.vdp2width)];
   int i;

   if (titan_back_cache && y >= 0 && y < 512 && color != 0xFFFFFFFF)
   {
      // lines sit at y * width in the buffer: another width moves them all
      if (tt_back_width[tt_bs] != tt_context.vdp2width)
      {
         memset(tt_back_color[tt_bs], 0, sizeof(tt_back_color[0]));
         tt_back_width[tt_bs] = tt_context.vdp2width;
      }
      if (tt_back_color[tt_bs][y] == color + 1)
         return;
      tt_back_color[tt_bs][y] = color + 1;
   }
   else if (y >= 0 && y < 512)
      tt_back_color[tt_bs][y] = 0;

   for (i = 0; i < tt_context.vdp2width; i++)
      buffer[i].pixel = color;
}

void TitanPutLineHLine(int linescreen, s32 y, u32 color)
{
   if (linescreen == 0) return;

   {
      u32 * buffer = tt_context.linescreen[linescreen] + y;
      *buffer = color;
   }
}

void TitanPutPixel(int priority, s32 x, s32 y, u32 color, int linescreen, vdp2draw_struct* info)
{
   if (priority == 0) return;

   {
      int pos = (y * tt_context.vdp2width) + x;
      struct PixelData * p = &tt_context.vdp2framebuffer[info->titan_which_layer][pos];
      p->pixel = color;
      p->priority = priority;
      p->linescreen = linescreen;
      p->shadow_enabled = info->titan_shadow_enabled;
      p->shadow_type = info->titan_shadow_type;
   }
}

// Row y of a layer buffer of the frame being drawn (same place TitanPutPixel writes to).
struct PixelData * TitanLayerRow(int layer, s32 y)
{
   return &tt_context.vdp2framebuffer[layer][y * tt_context.vdp2width];
}

void TitanPutHLine(int priority, s32 x, s32 y, s32 width, u32 color)
{
   if (priority == 0) return;

   {
      struct PixelData * buffer = &tt_context.vdp2framebuffer[priority][ (y * tt_context.vdp2width) + x];
      int i;

      for (i = 0; i < width; i++)
         buffer[i].pixel = color;
   }
}

void TitanRenderLines(pixel_t * dispbuffer, int start_line, int end_line)
{
   int x, y, layer_y;
   u32 dot;
   int line_increment, interlace_line;

   if (!tt_r->inited || (!tt_r->trans))
   {
      return;
   }

   TitanInterlaceInfo(&interlace_line, &line_increment);

   set_layer_y(start_line, &layer_y);

   if (titan_fast >= 2)
   {
      const int width = tt_r->vdp2width;
      const int nactive = tr_nactive;
      int n;

      for (y = start_line + interlace_line; y < end_line; y += line_increment)
      {
         const int base = layer_y * width;
         const struct PixelData * rows[6];
         const struct PixelData * back = tt_r->backscreen + base;
         pixel_t * out = dispbuffer + (y * width);

         for (n = 0; n < nactive; n++)
            rows[n] = tt_r->vdp2framebuffer[tr_active[n]] + base;

         for (x = 0; x < width; x++)
         {
            // same choice as TitanDigPixel: priority first (7..1), then layer number (sprite layer first)
            struct PixelData pixel_stack[2] = { 0 };
            const struct PixelData * top = NULL, * second = NULL;
            int ktop = 0, ksecond = 0;

            for (n = 0; n < nactive; n++)
            {
               const struct PixelData * p = &rows[n][x];
               int k;

               if (p->priority == 0 || p->priority > 7)
                  continue;
               k = (p->priority << 3) | tr_active[n];
               if (k > ktop)
               {
                  second = top; ksecond = ktop;
                  top = p; ktop = k;
               }
               else if (k > ksecond)
               {
                  second = p; ksecond = k;
               }
            }
            if (!top)
               pixel_stack[0] = back[x];
            else
            {
               pixel_stack[0] = *top;
               pixel_stack[1] = second ? *second : back[x];
            }
            dot = TitanDigFinish(pixel_stack, y);
            out[x] = dot ? TitanFixAlpha(dot) : 0;
         }
         layer_y++;
      }
      return;
   }
   
   for (y = start_line + interlace_line; y < end_line; y += line_increment)
   {
      for (x = 0; x < tt_r->vdp2width; x++)
      {
         int i = (y * tt_r->vdp2width) + x;
         int layer_pos = (layer_y * tt_r->vdp2width) + x;

         dispbuffer[i] = 0;

         dot = TitanDigPixel(layer_pos, y);

         if (dot)
         {
            dispbuffer[i] = TitanFixAlpha(dot);
         }
      }

      layer_y++;
   }
}

//num + 1 needs to be an even number to avoid issues with interlace modes
void VIDSoftSetNumPriorityThreads(int num)
{
   vidsoft_num_priority_threads = num > 5 ? 5 : num;

   if (num == 2)
      vidsoft_num_priority_threads = 1;

   if (num == 4)
      vidsoft_num_priority_threads = 3;
}

void TitanStartPriorityThread(int which)
{
   YabFlagSet(&priority_thread_context.draw_finished[which], 0);
   YabFlagSet(&priority_thread_context.need_draw[which], 1);
   YabThreadWake(YAB_THREAD_VIDSOFT_PRIORITY_0 + which);
}

void TitanWaitForPriorityThread(int which)
{
   while (!YabFlagGet(&priority_thread_context.draw_finished[which]))
   {
      if (tt_r != &tt_context)
         YabThreadYield();
   }
}

void TitanRenderThreads(pixel_t * dispbuffer, int can_use_simplified)
{
   int i;
   int total_jobs = vidsoft_num_priority_threads + 1;//main thread runs a job
   int num_lines_per_job = tt_r->vdp2height / total_jobs;
   int remainder = tt_r->vdp2height % total_jobs;
   int starts[6] = { 0 }; 
   int ends[6] = { 0 };

   priority_thread_context.dispbuffer = dispbuffer;
   priority_thread_context.use_simplified = can_use_simplified;

   for (i = 0; i < total_jobs; i++)
   {
      starts[i] = num_lines_per_job * i;
      ends[i] = ((i + 1) * num_lines_per_job);
   }

   for (i = 0; i < vidsoft_num_priority_threads; i++)
   {
      priority_thread_context.lines[i].start = starts[i+1];
      priority_thread_context.lines[i].end = ends[i+1];
   }

   //put any remaining lines on the last thread
   priority_thread_context.lines[vidsoft_num_priority_threads - 1].end += remainder;

   for (i = 0; i < vidsoft_num_priority_threads; i++)
   {
      TitanStartPriorityThread(i);
   }

   TitanRenderSimplifiedCheck(dispbuffer, starts[0], ends[0], can_use_simplified);

   for (i = 0; i < vidsoft_num_priority_threads; i++)
   {
      TitanWaitForPriorityThread(i);
   }
}

// Reads the live VDP2 registers: emulation thread only.
static int TitanRenderDecide(void)
{
   int can_use_simplified_rendering = 1;

   if (!tt_context.inited || (!tt_context.trans))
   {
      return -1;
   }

   //using color calculation
   if ((Vdp2Regs->CCCTL & 0x807f) != 0)
      can_use_simplified_rendering = 0;

   //using special priority
   if ((Vdp2Regs->SFPRMD & 0x3ff) != 0)
      can_use_simplified_rendering = 0;

   //using line screen
   if ((Vdp2Regs->LNCLEN & 0x1f) != 0)
      can_use_simplified_rendering = 0;

   //using shadow
   if ((Vdp2Regs->SDCTL & 0x13F) != 0)
      can_use_simplified_rendering = 0;

   tt_context.layer_priority[TITAN_NBG0] = Vdp2Regs->PRINA & 0x7;
   tt_context.layer_priority[TITAN_NBG1] = ((Vdp2Regs->PRINA >> 8) & 0x7);
   tt_context.layer_priority[TITAN_NBG2] = (Vdp2Regs->PRINB & 0x7);
   tt_context.layer_priority[TITAN_NBG3] = ((Vdp2Regs->PRINB >> 8) & 0x7);
   tt_context.layer_priority[TITAN_RBG0] = (Vdp2Regs->PRIR & 0x7);

   {
      int layer;
      tr_nactive = 0;
      for (layer = TITAN_SPRITE; layer >= 0; layer--)
         if (titan_layer_dirty[layer])
            tr_active[tr_nactive++] = layer;
   }
   tr_sprite_window = (Vdp2Regs->SPCTL & 0x10) != 0;
   tr_interlace = vdp2_interlace;
   tr_odd_frame = vdp2_is_odd_frame;
   tr_simplified = can_use_simplified_rendering;
   return 0;
}

static void TitanRenderGo(pixel_t * dispbuffer)
{
   if (vidsoft_num_priority_threads > 0)
   {
      TitanRenderThreads(dispbuffer, tr_simplified);
   }
   else
   {
      TitanRenderSimplifiedCheck(dispbuffer, 0, tt_r->vdp2height, tr_simplified);
   }
}

void TitanRender(pixel_t * dispbuffer)
{
   tt_r = &tt_context;
   if (TitanRenderDecide() < 0)
      return;
   TitanRenderGo(dispbuffer);
}

// Emulation thread, all layer threads idle: freeze the frame that was just drawn for TitanRenderRun and move
// the video core to the other set of buffers. Returns 0 when there is nothing to composite.
int TitanRenderPrepare(void)
{
   int i;

   if (TitanRenderDecide() < 0)
      return 0;

   tt_render = tt_context;
   for (i = 1; i < 4; i++)
   {
      memcpy(tt_render_linescreen[i], tt_context.linescreen[i], sizeof(u32) * 512);
      tt_render.linescreen[i] = tt_render_linescreen[i];
   }
   tt_r = &tt_render;

   tt_set ^= 1;
   for (i = 0; i < 6; i++)
      tt_context.vdp2framebuffer[i] = tt_layers[tt_set][i];
   tt_last_bs = tt_bs;
   tt_bs ^= 1;
   tt_context.backscreen = tt_back[tt_bs];
   tt_flipped = 1;
   tt_last_valid = 1;
   return 1;
}

// The layers were not drawn again: go back to the buffers of the last composite (nobody writes them).
void TitanKeepLayers(void)
{
   int i;

   if (!tt_flipped)
      return;
   tt_flipped = 0;
   tt_set ^= 1;
   for (i = 0; i < 6; i++)
      tt_context.vdp2framebuffer[i] = tt_layers[tt_set][i];
}

// Emulation thread, no composite running, layers unchanged since the last composite: would a composite now give
// the same picture? Compares everything TitanRenderLines reads besides the layer buffers.
int TitanSameAsLast(int layers_redrawn)
{
   int old_simplified = tr_simplified, old_sprite_window = tr_sprite_window, old_interlace = tr_interlace;
   int old_nactive = tr_nactive, old_active[6], i, y, height;

   if (!tt_last_valid)
      return 0;
   memcpy(old_active, tr_active, sizeof(old_active));
   if (TitanRenderDecide() < 0)
      return 0;
   if (tr_interlace || old_interlace)
      return 0;
   if (tr_simplified != old_simplified || tr_sprite_window != old_sprite_window || tr_nactive != old_nactive ||
       memcmp(old_active, tr_active, sizeof(int) * tr_nactive))
      return 0;
   if (memcmp(tt_context.layer_priority, tt_render.layer_priority, sizeof(tt_context.layer_priority)) ||
       tt_context.blend != tt_render.blend || tt_context.trans != tt_render.trans ||
       tt_context.vdp2width != tt_render.vdp2width || tt_context.vdp2height != tt_render.vdp2height)
      return 0;
   // checking mode draws the unchanged layers again into the other set: the buffers differ, the contents must not
   for (i = 0; !layers_redrawn && i < 6; i++)
      if (tt_context.vdp2framebuffer[i] != tt_render.vdp2framebuffer[i])
         return 0;
   height = tt_context.vdp2height;
   if (height > 512 || tt_back_width[tt_bs] != tt_context.vdp2width || tt_back_width[tt_last_bs] != tt_context.vdp2width)
      return 0;
   for (y = 0; y < height; y++)
      if (tt_back_color[tt_bs][y] == 0 || tt_back_color[tt_bs][y] != tt_back_color[tt_last_bs][y])
         return 0;
   for (i = 1; i < 4; i++)
      if (memcmp(tt_context.linescreen[i], tt_render_linescreen[i], sizeof(u32) * 512))
         return 0;
   return 1;
}

// Checking aid: number of layers whose two buffers differ over the visible area.
int TitanCompareSets(void)
{
   int i, n = 0;
   size_t size = sizeof(struct PixelData) * tt_context.vdp2width * tt_context.vdp2height;

   for (i = 0; i < 6; i++)
      if (memcmp(tt_layers[0][i], tt_layers[1][i], size))
      {
         size_t k, cnt = 0, first = 0;
         const u8 * x = (const u8 *)tt_layers[0][i], * y = (const u8 *)tt_layers[1][i];
         for (k = 0; k < size; k++)
            if (x[k] != y[k]) { if (!cnt) first = k; cnt++; }
         fprintf(stderr, "REUSEDIFF layer=%d bytes=%u first=%u (pixel %u,%u field byte %u) %dx%d dirty=%d/%d\n", i, (unsigned)cnt,
                 (unsigned)first, (unsigned)(first / 8 % tt_context.vdp2width), (unsigned)(first / 8 / tt_context.vdp2width),
                 (unsigned)(first % 8), tt_context.vdp2width, tt_context.vdp2height, titan_layer_dirty2[0][i], titan_layer_dirty2[1][i]);
         n++;
      }
   return n;
}

// Any thread: composite the frame frozen by TitanRenderPrepare.
void TitanRenderRun(pixel_t * dispbuffer)
{
   TitanRenderGo(dispbuffer);
}

#ifdef WORDS_BIGENDIAN
void TitanWriteColor(pixel_t * dispbuffer, s32 bufwidth, s32 x, s32 y, u32 color)
{
   int pos = (y * bufwidth) + x;
   pixel_t * buffer = dispbuffer + pos;
   *buffer = ((color >> 24) & 0xFF) | ((color >> 8) & 0xFF00) | ((color & 0xFF00) << 8) | ((color & 0xFF) << 24);
}
#else
void TitanWriteColor(pixel_t * dispbuffer, s32 bufwidth, s32 x, s32 y, u32 color)
{
   int pos = (y * bufwidth) + x;
   pixel_t * buffer = dispbuffer + pos;
   *buffer = color;
}
#endif
