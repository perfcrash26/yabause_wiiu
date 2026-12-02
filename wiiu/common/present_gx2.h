/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* GX2 present for the Wii U frontends, see present_gx2.c */
#ifndef PRESENT_GX2_H
#define PRESENT_GX2_H
#include <stddef.h>
#include <stdint.h>
int present_init(void);
void present_frame(const void *data, unsigned w, unsigned h, size_t pitch);
void present_shutdown(void);
/* GX2 on its own thread (core 0-2); present_frame then never waits. Returns 0 when GX2 did not come up. */
int present_thread_start(int core);
int present_thread_active(void);
void present_thread_exit(void);
extern volatile uint32_t present_thr_submitted, present_thr_drawn, present_thr_dropped;
/* menu overlay of the player (present thread only): PRESENT_UI_W x PRESENT_UI_H RGBA8 (0xRRGGBBAA), alpha blended
 * over the whole screen, TV and GamePad; the buffer is copied at once. NULL hides it. */
#define PRESENT_UI_W 854
#define PRESENT_UI_H 480
void present_ui_show(const uint32_t *rgba);
/* the game picture goes black until the next present_frame */
void present_blank(void);
/* the app is leaving: nothing is drawn from here on (call before SYSLaunchMenu, and when ProcUI ends the app) */
void present_freeze(void);

#endif
