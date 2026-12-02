/*  Layer buffers of the compositor: allocation and clear (VIDSOFT_FAST, portgroups.h).

    With the group on, the buffers are aligned to the 32-byte cache line so that a PowerPC host can clear them
    with dcbz (titan_t1_clear bit 1), which zeroes a whole line without reading it first. Other hosts, and the
    build without the group, allocate and clear as upstream does.

    A part of titan.c, included there; this file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#ifndef TITAN_CLEAR_H
#define TITAN_CLEAR_H

#include <stdlib.h>
#include <string.h>
#include "../portgroups.h"

#if VIDSOFT_FAST && (defined(__PPC__) || defined(__powerpc__))
#define TITAN_CLEAR_DCBZ 1
#include <malloc.h>   /* memalign (newlib) */
#else
#define TITAN_CLEAR_DCBZ 0
#endif

static void * TitanAllocLayer(size_t n)
{
#if TITAN_CLEAR_DCBZ
   void * p = memalign(32, n);
   if (p)
      memset(p, 0, n);
   return p;
#else
   return calloc(1, n);
#endif
}

static void TitanClear(void * p, size_t n)
{
#if TITAN_CLEAR_DCBZ
   if ((titan_t1_clear & 1) && !((size_t)p & 31))
   {
      u8 * q = (u8 *)p;
      size_t k = n & ~(size_t)31, o;
      for (o = 0; o < k; o += 32)
         __asm__ volatile ("dcbz 0,%0" : : "b" (q + o) : "memory");
      if (n > k)
         memset(q + k, 0, n - k);
      return;
   }
#endif
   memset(p, 0, n);
}

#endif
