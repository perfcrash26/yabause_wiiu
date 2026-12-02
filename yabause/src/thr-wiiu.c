/*  Yabause thread layer for the Wii U (wut, coreinit).

    Each thread is created on a fixed core: Cafe OS does not move a running thread between cores, so the core
    is chosen here. The emulation runs on the main thread (core 1); helpers go to cores 0 and 2 in turn, or to
    the core set in yab_wiiu_thread_core[] before the thread starts.

    Sleep/wake use an auto-reset event per thread: a wake sent before the sleep stays set, so it is not lost.

    This file is part of Yabause (GPL-2.0-or-later, see COPYING).
*/
#include <malloc.h>
#include <string.h>
#include <coreinit/thread.h>
#include <coreinit/event.h>
#include <coreinit/time.h>

#include "core.h"
#include "threads.h"

#define THR_STACK (256 * 1024)

struct thd_s {
   int running;
   OSThread *thd;
   void *stack;
   OSEvent wake;
   void (*func)(void *);
   void *arg;
};

static struct thd_s thread_handle[YAB_NUM_THREADS];
static int next_core;

/* core for each thread id, plus one: 0 = alternate between cores 0 and 2 */
int yab_wiiu_thread_core[YAB_NUM_THREADS];
int yab_wiiu_thread_prio = 16;

static int thread_entry(int argc, const char **argv)
{
   struct thd_s *h = (struct thd_s *)argv;
   (void)argc;
   h->func(h->arg);
   return 0;
}

int YabThreadStart(unsigned int id, void (*func)(void *), void *arg)
{
   struct thd_s *h = &thread_handle[id];
   int core;
   OSThreadAttributes attr;

   if (h->running == 1)
      return -1;

   core = yab_wiiu_thread_core[id] - 1;
   if (core < 0 || core > 2) {
      core = next_core ? 2 : 0;
      next_core ^= 1;
   }
   attr = core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1
                                                                 : OS_THREAD_ATTRIB_AFFINITY_CPU2;

   h->thd = memalign(16, sizeof(OSThread));
   h->stack = memalign(16, THR_STACK);
   if (!h->thd || !h->stack)
      return -1;
   memset(h->thd, 0, sizeof(OSThread));
   OSInitEvent(&h->wake, FALSE, OS_EVENT_MODE_AUTO);
   h->func = func;
   h->arg = arg;
   if (!OSCreateThread(h->thd, thread_entry, 0, (char *)h, (char *)h->stack + THR_STACK, THR_STACK,
                       yab_wiiu_thread_prio, attr))
      return -1;
   OSSetThreadName(h->thd, "yabause");
   h->running = 1;
   OSResumeThread(h->thd);
   return 0;
}

void YabThreadWait(unsigned int id)
{
   struct thd_s *h = &thread_handle[id];
   int result;

   if (h->running != 1)
      return;
   OSJoinThread(h->thd, &result);
   free(h->thd);
   free(h->stack);
   h->running = 0;
}

void YabThreadYield(void)
{
   OSYieldThread();
}

void YabThreadSleep(void)
{
   OSThread *self = OSGetCurrentThread();
   unsigned int i;

   for (i = 0; i < YAB_NUM_THREADS; i++)
      if (thread_handle[i].running == 1 && thread_handle[i].thd == self) {
         OSWaitEvent(&thread_handle[i].wake);
         return;
      }
}

void YabThreadRemoteSleep(unsigned int id)
{
   (void)id;
}

void YabThreadWake(unsigned int id)
{
   if (thread_handle[id].running != 1)
      return;
   OSSignalEvent(&thread_handle[id].wake);
}

unsigned int YabThreadUsec(void)
{
   return (unsigned int)OSTicksToMicroseconds(OSGetSystemTime());
}
