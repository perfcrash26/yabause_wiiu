/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* Wii U: memory for the SH-2 recompiler's generated code, see codegen_wiiu.c */
#ifndef CODEGEN_WIIU_H
#define CODEGEN_WIIU_H
void codegen_wiiu_register(void);	/* once at start, on the thread that will run the emulation */
#endif
