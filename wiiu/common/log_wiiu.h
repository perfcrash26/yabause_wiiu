/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* Log of the Wii U frontends: lines "[saturn +s.ms] ..." to the Cafe log and, once the network is up, over UDP
 * (port 4405, the workspace's shared log; the tag tells the projects apart). */
#ifndef LOG_WIIU_H
#define LOG_WIIU_H
void log_wiiu_open(void);		/* Cafe log; the times of the lines count from here */
void log_wiiu_net(int wait_ms);		/* waits up to wait_ms for the network, then starts the UDP log */
void log_wiiu_close(void);
void blog(const char *fmt, ...);
#endif
