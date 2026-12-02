/*  SH-2 to PowerPC recompiler: the host's memory for generated code, given by the platform layer.

    The recompiler itself has no platform code. A frontend on a PowerPC host hands these two functions over
    before the first game is loaded (Wii U: wiiu/common/codegen_wiiu.c); without them, or when area() fails,
    the SH-2 core runs its block cache without generated code.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#ifndef SH2PPC_HOST_H
#define SH2PPC_HOST_H

#include <stdint.h>

typedef struct
{
   /* the area generated code may live in: 1 and its address and size in bytes, or 0 if code cannot be
      generated here (and now: it is asked on the thread that will run the code) */
   int (*area)(void **base, uint32_t *bytes);
   /* copy words 32-bit words to dst inside the area and make them ready to run (write access, cache flushes) */
   void (*commit)(uint32_t *dst, const uint32_t *src, int words);
} sh2ppc_host_ops;

void sh2ppc_set_host(const sh2ppc_host_ops *ops);

#endif
