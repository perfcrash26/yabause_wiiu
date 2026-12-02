/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* Yabause Wii U player internals shared by player.c (core glue, game loop), player_input.c (controllers) and
 * player_menu.c (launcher, pause menu, settings). Not a public interface.
 * Structure from our pcsx_rearmed Wii U port (frontend/wiiu_player). */
#ifndef PLAYER_INT_H
#define PLAYER_INT_H
#include <stddef.h>
#include <stdint.h>
#include "log_wiiu.h"
#include "pads_wiiu.h"

#define HOME_DIR "fs:/vol/external01/wiiu/yabause"
#define HOME_DIR_SHOWN "sd:/wiiu/yabause"
#define TEST_GAMES "fs:/vol/external01/wiiu/sat_bench/games"	/* the bench's games folder is listed too */
#ifndef PLAYER_VERSION
#define PLAYER_VERSION "Yabause 0.9.15-Exp1"
#endif
#ifndef PLAYER_BUILD
#define PLAYER_BUILD "dev"
#endif
#define MAX_GAMES 300

/* WHBProcIsRunning (serves ProcUI); once it says no, the system is closing the app and the picture is frozen */
int player_running(void);

/* ---- game list (player.c) ---- */
extern char games[MAX_GAMES][300];	/* full paths */
extern char names[MAX_GAMES][128];	/* file names without the extension, sorted */
extern int n_games;
void games_scan(void);
int bios_find(char *name, size_t n);	/* 1 and the file name if a BIOS the core accepts is in system/ */

/* ---- settings (player_menu.c) ----
 * settings.txt (all games): padmap=shared|separate (pads_padmap, pads_wiiu.h). gamecfg/<game>.txt: cart=auto|none|1M_ram|4M_ram. */
extern char cfg_cart[16];	/* the game's cartridge setting: auto (by product number, cart_db.c) or the core's
				 * yabause_addon_cartridge value */
const char *cart_db_lookup(const char *product, const char **name);	/* cart_db.c */
void settings_load_global(void);
void settings_load_game(int g);

/* ---- save states for the loaded game, slots 1-4 (player.c) ---- */
int state_save_slot(int slot);
int state_load_slot(int slot);
int state_slot_used(int slot);
void player_reset_game(void);

/* ---- input: ../common/pads_wiiu.h; here the menus' view of it (player_menu.c) ---- */
uint32_t input_ui(void);		/* input_read, then the UI_B_* buttons held */

/* ---- menus (player_menu.c) ---- */
int menu_launcher(const char *autostart, const char *message);	/* games[] index to play, -1: quit */
enum { MENU_RESUME, MENU_TO_LIST, MENU_QUIT };
int menu_ingame(const char *title);
#endif
