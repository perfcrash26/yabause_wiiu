/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/*
 * Yabause Wii U player: a libretro frontend a person can use (pick a game, play, pause, save states, quit).
 * Structure from our pcsx_rearmed Wii U port (frontend/wiiu_player/player.c); the Wii U parts (GX2 present thread,
 * AX audio, raw disc reads, log, controllers) are in ../common.
 *
 *   - picture: the core's RGB565 frame through the GX2 present thread on core 0 (present_gx2.c)
 *   - sound: AX, and the emulation is paced by the audio clock (audio_ax.c): a full queue makes the emulation
 *     wait, so a game that is fast enough runs at exactly the rate the sound is played; a game that is too slow
 *     never waits and builds no lag. Without AX a timer paces the frames.
 *   - emulation and generated code on the main thread (core 1)
 *   - speed switches at their defaults: SH-2 recompiler, four render threads, frame reuse
 *
 * Files (sd:/wiiu/yabause): games/ (.cue with its track files, .chd, .iso; one level of subfolders; the bench's
 * sd:/wiiu/sat_bench/games is listed too), system/ (BIOS: saturn_bios.bin, sega_101.bin or mpr-17933.bin),
 * saves/ (backup RAM, <game>.srm: written while a game runs when it changed, at most every 10 s, when the pause
 * menu opens and when the game closes), states/ (<game>.state1-4),
 * settings.txt (all games), gamecfg/<game>.txt, last.txt, shots/ (tests), config.txt.
 *
 * In game: HOME = the pause menu; hold - and press L = save state slot 1, - and R = load it; hold - and + for a
 * second = quit to the Wii U Menu. Controllers and the Saturn button mapping: ../common/pads_wiiu.c.
 *
 * config.txt (key=value), all for development and tests:
 *   autostart=<n or text>   start the n-th game of the list (1-based) or the first whose name contains the text
 *   exit_frames=<n>         quit to the Wii U Menu after n game frames (counted over the whole launch)
 *   test_input=<file>       scripted controllers and screenshot points (pads_wiiu.c); a name without a path
 *                           is looked up in sd:/wiiu/yabause
 *   shot=<frame>[,<frame>...] shotevery=<n>   the game picture as shots/<game>_f<frame>.ppm
 *   hashevery=<n>           a FRAME line every n frames: picture hash, and the chained picture and sound hashes
 *                           as the bench logs them (same state, no input, fixedtime=1: the same numbers)
 *   test_loadstate=<name>   load states/<name> right after the game starts
 *   audiodump=<name>        the samples handed to AX as shots/<name> (s16le stereo) and the number of samples
 *                           of each frame as shots/<name>.frames, with AUDIO lines
 *   padlog=1                PAD lines (controller buttons -> Saturn pads) and SATPORT lines (the core's port data)
 *   test_port2=0            nothing in Saturn port 2, as in the bench (for comparing hashes with bench runs)
 *   test_bupdirty=<n>       marks the backup RAM as written at frames n and 2n (exercises the save during play)
 *   audiolaw=0              the first play rate rule (../common/audio_law.h), audio_queue=<samples> the queue depth
 *   test_work=<a>,<b>       every frame is made to take at least a ms (even frames) / b ms (odd frames) of work
 *   hashevery=600 on the console gives FRAME lines to compare with a Cemu run. (The core's speed switches are
 *   fixed at build time, yabause/src/portgroups.h; their old keys are accepted and logged as fixed.)
 *   fixedtime=1             the Saturn clock starts at a fixed time (repeatable runs)
 *   netwait=<ms>            how long to wait for the network at start (UDP log), default 4000
 *   yabause_<option>=<v>    a core option;  sh2_block=<n>  the SH-2 core switch (4 = recompiler)
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#include "libretro.h"

#include <coreinit/systeminfo.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <sysapp/launch.h>
#include <whb/proc.h>
#include "present_gx2.h"
#include "audio_ax.h"
#include "audio_law.h"
#include "fsraw_wiiu.h"
#include "codegen_wiiu.h"
#include "player_int.h"
#include "ui/ui.h"

/* The emulated Saturn ran into an invalid opcode (the core reports it and goes on executing whatever follows):
 * from then on nothing of its memory is saved, and the player says so on screen. */
static int machine_dead;

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
	char buf[800];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (strstr(buf, "invalid opcode"))
		machine_dead = 1;
	blog("core%d: %s", (int)level, buf);
}

/* ---- config ---- */
#define MAX_OPTS 32
static char opt_key[MAX_OPTS][48], opt_val[MAX_OPTS][48];
static int n_opts;
static char cfg_autostart[100], cfg_test_input[300], cfg_loadstate[100], cfg_audiodump[64];
static int cfg_exit_frames, cfg_shot_every, cfg_hash_every, cfg_fixedtime, cfg_netwait = 4000, cfg_sh2_block = 4;
static int cfg_shots[32], n_cfg_shots, cfg_port2 = 1, cfg_bupdirty;
static int cfg_work[2];	/* test_work: least work per frame in ms, even / odd frames */
static int switch_key(const char *k, const char *v);
static char cfg_note[8][120];	/* config lines that could not be used: logged once the log is up */
static int n_cfg_note;

static void set_opt(const char *k, const char *v)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], k))
			break;
	if (i == n_opts) {
		if (n_opts == MAX_OPTS)
			return;
		n_opts++;
	}
	snprintf(opt_key[i], sizeof(opt_key[i]), "%s", k);
	snprintf(opt_val[i], sizeof(opt_val[i]), "%s", v);
}

static const char *get_opt(const char *k)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], k))
			return opt_val[i];
	return NULL;
}

static void read_config(void)
{
	char line[300];
	FILE *f = fopen(HOME_DIR "/config.txt", "r");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *k = line, *v, *e;
		while (*k == ' ' || *k == '\t')
			k++;
		e = k + strlen(k);
		while (e > k && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
			*--e = 0;
		if (!*k || *k == '#' || !(v = strchr(k, '=')))
			continue;
		*v++ = 0;
		if (!strcmp(k, "autostart")) snprintf(cfg_autostart, sizeof(cfg_autostart), "%s", v);
		else if (!strcmp(k, "exit_frames")) cfg_exit_frames = atoi(v);
		else if (!strcmp(k, "test_input")) {
			if (strchr(v, '/'))
				snprintf(cfg_test_input, sizeof(cfg_test_input), "%s", v);
			else
				snprintf(cfg_test_input, sizeof(cfg_test_input), HOME_DIR "/%s", v);
		} else if (!strcmp(k, "shotevery")) cfg_shot_every = atoi(v);
		else if (!strcmp(k, "shot")) {
			char *tok, *save;
			for (tok = strtok_r(v, ",", &save); tok && n_cfg_shots < 32; tok = strtok_r(NULL, ",", &save))
				cfg_shots[n_cfg_shots++] = atoi(tok);
		} else if (!strcmp(k, "hashevery")) cfg_hash_every = atoi(v);
		else if (!strcmp(k, "test_loadstate")) snprintf(cfg_loadstate, sizeof(cfg_loadstate), "%s", v);
		else if (!strcmp(k, "audiodump")) snprintf(cfg_audiodump, sizeof(cfg_audiodump), "%s", v);
		else if (!strcmp(k, "padlog")) input_log = atoi(v);
		else if (!strcmp(k, "fixedtime")) cfg_fixedtime = atoi(v);
		else if (!strcmp(k, "test_port2")) cfg_port2 = atoi(v);
		else if (!strcmp(k, "test_bupdirty")) cfg_bupdirty = atoi(v);
		else if (!strcmp(k, "test_work")) sscanf(v, "%d,%d", &cfg_work[0], &cfg_work[1]);
		else if (!strcmp(k, "audiolaw")) {
			audio_ax_law = atoi(v);
			audio_ax_high = audio_law_high(audio_ax_law);
		} else if (!strcmp(k, "audio_queue")) audio_ax_high = (unsigned)atoi(v) >= 1536 && atoi(v) <= 6144 ? (unsigned)atoi(v) : audio_ax_high;
		else if (switch_key(k, v)) ;
		else if (!strcmp(k, "netwait")) cfg_netwait = atoi(v);
		else if (!strcmp(k, "sh2_block")) cfg_sh2_block = atoi(v);
		else if (!strcmp(k, "fsraw")) wiiu_fsraw_on = atoi(v);
		else if (!strncmp(k, "yabause_", 8)) set_opt(k, v);
		else if (n_cfg_note < 8)
			snprintf(cfg_note[n_cfg_note++], sizeof(cfg_note[0]), "config: unknown key %s", k);
	}
	fclose(f);
}

/* the Saturn's clock: real time, or a fixed start for repeatable test runs */
time_t time(time_t *t)
{
	time_t v = cfg_fixedtime ? (time_t)1527811200 :
		   (time_t)(OSTicksToSeconds(OSGetTime()) + 946684800ll);	/* OSGetTime counts from 2000-01-01 */
	if (t)
		*t = v;
	return v;
}

/* as the bench: the same rand() on every host, so runs repeat */
static uint32_t rand_state = 1;
void srand(unsigned seed) { rand_state = seed; }
int rand(void)
{
	rand_state = rand_state * 1103515245u + 12345u;
	return (int)((rand_state >> 1) & 0x7fffffff);
}

/* the SH-2 core and its recompiler settings (yabause/src) */
extern int sh2_block, sh2ppc_native_max, sh2ppc_opt, sh2ppc_count, sh2ppc_pin;

/* The core's speed switches are fixed when the core is built (yabause/src/portgroups.h); config keys that used to
 * set them only say so. The SH-2 core is chosen here: 4 = the PowerPC recompiler. */
static const char *const switch_keys[] = { "reuse", "vdp1_reuse", "vdp1_split", "vdp1_fast", "t1_clear", "t2_copy", "t3_async",
					   "t4_layers", "titan_fast", "scroll_fast", "sprite_fast", "back_cache", "scu_idle" };
static int switch_key(const char *k, const char *v)
{
	unsigned i;
	(void)v;
	for (i = 0; i < sizeof(switch_keys) / sizeof(switch_keys[0]); i++)
		if (!strcmp(k, switch_keys[i])) {
			if (n_cfg_note < 8)
				snprintf(cfg_note[n_cfg_note++], sizeof(cfg_note[0]), "config: %s is fixed in this build", k);
			return 1;
		}
	return 0;
}

static void core_defaults(void)
{
	sh2_block = cfg_sh2_block;	/* 4: the PowerPC recompiler */
	sh2ppc_native_max = 255;
	sh2ppc_opt = 511;
	sh2ppc_pin = 0;
	sh2ppc_count = 0;
}

/* ---- libretro callbacks ---- */
static char sys_dir[300] = HOME_DIR "/system", save_dir[300] = HOME_DIR "/saves";
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static int frame_no, present_ok, audio_ok;
static uint32_t vhash_last, vsum, ahash;
static int want_hash, want_keep;
static uint16_t *keep;	/* copy of the last frame, for screenshots */
static unsigned keep_w, keep_h, last_w, last_h, dupes;
static FILE *audio_file, *audio_counts;
/* After a state load the next frames the core hands over were drawn before the load (the picture pipeline runs a
 * frame behind, and the first composite after the load still uses buffers of the old state): in the save / load
 * tests frames 1-3 after a load differed from the frames after the save, frame 4 on was equal. Those frames are
 * not shown; the last picture stays up meanwhile. */
#define STALE_FRAMES 3
static int present_skip;
static uint64_t audio_frames;
static uint32_t audio_this_frame;

static inline uint32_t fnv16(uint32_t h, uint16_t v)
{
	h = (h ^ (v & 0xff)) * 0x01000193u;
	return (h ^ (v >> 8)) * 0x01000193u;
}

static bool environment(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = save_dir;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		pixfmt = *(const enum retro_pixel_format *)data;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = core_log;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;
		v->value = get_opt(v->key);
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	default:
		return false;
	}
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (!data) {
		dupes++;
		return;	/* a dupe: the last picture stands */
	}
	last_w = w;
	last_h = h;
	if (want_hash || want_keep) {
		const uint8_t *row = data;
		uint32_t hsh = 0x811c9dc5u;
		unsigned x, y;
		if (want_keep && (w * h > keep_w * keep_h || !keep)) {
			free(keep);
			keep = malloc((size_t)w * h * 2);
			keep_w = w;
			keep_h = h;
		}
		for (y = 0; y < h; y++, row += pitch) {
			const uint16_t *p = (const uint16_t *)row;
			for (x = 0; x < w; x++)
				hsh = fnv16(hsh, p[x]);
			if (want_keep && keep)
				memcpy(keep + (size_t)y * w, p, (size_t)w * 2);
		}
		if (want_keep) {
			keep_w = w;
			keep_h = h;
		}
		vhash_last = hsh;
	}
	if (present_skip > 0)
		present_skip--;
	else if (present_ok)
		present_frame(data, w, h, pitch);
}

static size_t audio_batch(const int16_t *d, size_t n)
{
	size_t i;
	if (cfg_hash_every)
		for (i = 0; i < n * 2; i++)
			ahash = fnv16(ahash, (uint16_t)d[i]);
	if (audio_file)
		for (i = 0; i < n * 2; i++) {
			fputc(d[i] & 0xff, audio_file);
			fputc((d[i] >> 8) & 0xff, audio_file);
		}
	audio_frames += n;
	audio_this_frame += (uint32_t)n;
	if (audio_ok)
		audio_ax_push(d, n);
	return n;
}

static void audio_sample(int16_t l, int16_t r)
{
	int16_t s[2] = { l, r };
	audio_batch(s, 1);
}

static void input_poll(void) {}

/* the core's pad: libretro B/A/R are Saturn A/B/C, Y/X/L are X/Y/Z, L2/R2 are L/R (libretro.c) */
static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	static const struct { unsigned id; uint32_t sat; } m[] = {
		{ RETRO_DEVICE_ID_JOYPAD_UP, SAT_UP }, { RETRO_DEVICE_ID_JOYPAD_DOWN, SAT_DOWN },
		{ RETRO_DEVICE_ID_JOYPAD_LEFT, SAT_LEFT }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, SAT_RIGHT },
		{ RETRO_DEVICE_ID_JOYPAD_B, SAT_A }, { RETRO_DEVICE_ID_JOYPAD_A, SAT_B }, { RETRO_DEVICE_ID_JOYPAD_R, SAT_C },
		{ RETRO_DEVICE_ID_JOYPAD_Y, SAT_X }, { RETRO_DEVICE_ID_JOYPAD_X, SAT_Y }, { RETRO_DEVICE_ID_JOYPAD_L, SAT_Z },
		{ RETRO_DEVICE_ID_JOYPAD_L2, SAT_L }, { RETRO_DEVICE_ID_JOYPAD_R2, SAT_R },
		{ RETRO_DEVICE_ID_JOYPAD_START, SAT_START },
	};
	unsigned i;
	(void)index;
	if (port >= SAT_PORTS || device != RETRO_DEVICE_JOYPAD)
		return 0;
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (m[i].id == id)
			return (input_saturn[port] & m[i].sat) != 0;
	return 0;
}

/* padlog=1: what the Saturn sees on its two ports (the core's SMPC port data, yabause/src/smpc.h): a directly
 * connected peripheral is F1, a standard digital pad has id 02 and two bytes of buttons, 0 = pressed */
typedef struct { int offset, size; uint8_t data[256]; } port_data;
extern port_data PORTDATA1, PORTDATA2;

static void port_text(const port_data *p, char *out, size_t n)
{
	static const struct { int byte; uint8_t bit; uint32_t sat; } b[] = {
		{ 2, 0x10, SAT_UP }, { 2, 0x20, SAT_DOWN }, { 2, 0x40, SAT_LEFT }, { 2, 0x80, SAT_RIGHT }, { 2, 0x08, SAT_START },
		{ 2, 0x04, SAT_A }, { 2, 0x01, SAT_B }, { 2, 0x02, SAT_C }, { 3, 0x40, SAT_X }, { 3, 0x20, SAT_Y },
		{ 3, 0x10, SAT_Z }, { 3, 0x08, SAT_L }, { 3, 0x80, SAT_R },
	};
	char names[100];
	uint32_t sat = 0;
	unsigned i;
	for (i = 0; i < sizeof(b) / sizeof(b[0]); i++)
		if (!(p->data[b[i].byte] & b[i].bit))
			sat |= b[i].sat;
	sat_names(sat, names, sizeof(names));
	snprintf(out, n, "%02X %02X %s[%s]", p->data[0], p->data[1],
		 p->data[0] == 0xF1 && p->data[1] == 0x02 ? "digital pad " : "", names);
}

static void port_log(void)
{
	static uint8_t prev[2][4];
	char a[140], b[140];
	if (!memcmp(prev[0], PORTDATA1.data, 4) && !memcmp(prev[1], PORTDATA2.data, 4))
		return;
	memcpy(prev[0], PORTDATA1.data, 4);
	memcpy(prev[1], PORTDATA2.data, 4);
	port_text(&PORTDATA1, a, sizeof(a));
	port_text(&PORTDATA2, b, sizeof(b));
	blog("SATPORT f=%d port1=%s port2=%s", frame_no, a, b);
}

/* ---- game list ---- */
char games[MAX_GAMES][300], names[MAX_GAMES][128];
int n_games;

static int has_ext(const char *n, const char *ext)
{
	const char *e = strrchr(n, '.');
	return e && !strcasecmp(e, ext);
}

/* the image types that were tested with this build's core: .cue (+ .bin / .iso tracks), .chd and a bare .iso.
 * The core also knows .ccd and .mds; they are untested and not listed. */
static int is_game(const char *n)
{
	return has_ext(n, ".cue") || has_ext(n, ".chd") || has_ext(n, ".iso");
}

/* games in <dir> and one level of subfolders. A .iso next to a .cue of the same name is that .cue's data track
 * and is not listed by itself. */
static void scan(const char *dir, int depth)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d)
		return;
	while ((e = readdir(d))) {
		char p[300], *dot;
		struct stat st;
		if (e->d_name[0] == '.')
			continue;
		if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p))
			continue;
		if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
			if (depth == 0)
				scan(p, 1);
			continue;
		}
		if (!is_game(e->d_name) || n_games >= MAX_GAMES || strlen(e->d_name) >= sizeof(names[0]))
			continue;
		if (!has_ext(e->d_name, ".cue")) {
			char cue[304];
			snprintf(cue, sizeof(cue), "%s", p);
			strcpy(strrchr(cue, '.'), ".cue");
			if (stat(cue, &st) == 0)
				continue;
		}
		snprintf(games[n_games], sizeof(games[0]), "%s", p);
		snprintf(names[n_games], sizeof(names[0]), "%s", e->d_name);
		if ((dot = strrchr(names[n_games], '.')))
			*dot = 0;
		n_games++;
	}
	closedir(d);
}

void games_scan(void)
{
	int i, j;
	n_games = 0;
	scan(HOME_DIR "/games", 0);
	scan(TEST_GAMES, 0);
	for (i = 1; i < n_games; i++)	/* by name */
		for (j = i; j > 0 && strcasecmp(names[j - 1], names[j]) > 0; j--) {
			char t[300];
			memcpy(t, games[j], sizeof(games[0]));
			memcpy(games[j], games[j - 1], sizeof(games[0]));
			memcpy(games[j - 1], t, sizeof(games[0]));
			memcpy(t, names[j], sizeof(names[0]));
			memcpy(names[j], names[j - 1], sizeof(names[0]));
			memcpy(names[j - 1], t, sizeof(names[0]));
		}
	blog("games: %d found in " HOME_DIR_SHOWN "/games and sd:/wiiu/sat_bench/games", n_games);
	for (i = 0; i < n_games; i++)
		blog("games: %d %s", i + 1, games[i]);
}

/* the names the core looks for in the system directory, in its order (libretro.c retro_load_game) */
int bios_find(char *name, size_t n)
{
	static const char *const bios[] = { "saturn_bios.bin", "sega_101.bin", "mpr-17933.bin" };
	unsigned i;
	for (i = 0; i < sizeof(bios) / sizeof(bios[0]); i++) {
		char p[400];
		struct stat st;
		snprintf(p, sizeof(p), "%s/%s", sys_dir, bios[i]);
		if (stat(p, &st) == 0 && st.st_size > 0) {
			if (name)
				snprintf(name, n, "%s", bios[i]);
			return 1;
		}
	}
	return 0;
}

/* ---- screenshots of the game picture: PPM from the RGB565 frame ---- */
static char game_name[128];

static void write_shot(void)
{
	char path[500];
	FILE *f;
	unsigned i;
	if (!keep || !keep_w)
		return;
	snprintf(path, sizeof(path), HOME_DIR "/shots/%s_f%05d.ppm", game_name, frame_no);
	f = fopen(path, "wb");
	if (!f)
		return;
	fprintf(f, "P6\n%u %u\n255\n", keep_w, keep_h);
	for (i = 0; i < keep_w * keep_h; i++) {
		uint16_t p = keep[i];
		uint8_t rgb[3];
		if (pixfmt == RETRO_PIXEL_FORMAT_RGB565) {
			rgb[0] = (p >> 11) << 3;
			rgb[1] = ((p >> 5) & 63) << 2;
			rgb[2] = (p & 31) << 3;
		} else {
			rgb[0] = ((p >> 10) & 31) << 3;
			rgb[1] = ((p >> 5) & 31) << 3;
			rgb[2] = (p & 31) << 3;
		}
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
	blog("shot: %s (%ux%u vhash=%08x)", path, keep_w, keep_h, vhash_last);
}

/* ---- on-screen confirmation: a line over the game picture for 2 seconds (the present thread's overlay). The text
 * is taken up by the game loop, so one asked for inside the pause menu shows once the menu has closed. ---- */
static char toast_text[80];
static OSTime toast_until;

static void toast(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(toast_text, sizeof(toast_text), fmt, ap);
	va_end(ap);
	blog("osd: %s", toast_text);
}

static void toast_tick(void)
{
	if (toast_text[0]) {
		int w = ui_text_width(toast_text, 0);
		ui_clear(0x00000000u);	/* transparent: the game shows through */
		ui_rect(124, 28, w + 40, 40, UI_BG);
		ui_rect(124, 28, w + 40, 3, UI_ACCENT);
		ui_text(144, 38, toast_text, UI_TEXT, 0);
		ui_show();
		toast_text[0] = 0;
		toast_until = OSGetSystemTime() + OSSecondsToTicks(2);
	} else if (toast_until && OSGetSystemTime() >= toast_until) {
		ui_hide();
		toast_until = 0;
	}
}

/* ---- backup RAM (the Saturn's internal save memory, 64 KB; yabause/src/memory.c). The core writes
 * saves/<game>.srm only when the game closes, so a power-off would lose the save: the player also writes it while
 * the game runs, at a frame boundary on the main thread: 2 seconds after the game wrote to it (BupRamWritten; a
 * save in progress goes out whole), at most every 10 seconds, and at once when the pause menu opens. The file is the memory byte for byte, as the core's own
 * (T123Save type 1). Written to <file>.new with fsync, then renamed; a .new left alone by a power-off between
 * the remove and the rename is taken back at the next start of the game. ---- */
extern uint8_t *BupRam;
extern uint8_t BupRamWritten;
extern uint8_t Cs2GetRegionID(void);
#define BUP_SIZE 0x10000
#define BUP_EVERY_S 10
#define BUP_SETTLE_S 2
static OSTime bup_last, bup_dirty_since;
static uint8_t bup_good[BUP_SIZE];	/* the memory as last known good: at load and at each write */
static char bup_state[80];		/* for the "machine:" line */

static void bup_path(char *out, size_t n)
{
	snprintf(out, n, "%s/%s.srm", save_dir, game_name);
}

/* a backup RAM image: 64 KB that starts with the Saturn's format mark ("BackUpRam Format" on the odd bytes) */
static int bup_valid(const uint8_t *d, long size)
{
	static const char mark[] = "BackUpRam Format";
	int i;
	if (size != BUP_SIZE)
		return 0;
	for (i = 0; i < 16; i++)
		if (d[1 + 2 * i] != (uint8_t)mark[i])
			return 0;
	return 1;
}

/* before the core loads the file: take back an interrupted write, and put a file that is not a backup RAM image
 * aside (<file>.bad) so the core starts with freshly formatted memory instead of loading it */
static void bup_recover(void)
{
	static uint8_t buf[BUP_SIZE + 1];
	char p[500], tmp[510];
	struct stat st;
	FILE *f;
	long n;
	bup_path(p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	if (!stat(tmp, &st)) {
		if (stat(p, &st) != 0 && !rename(tmp, p))
			blog("SAVE recovered %s from an interrupted write", p);
		else
			remove(tmp);
	}
	if (!(f = fopen(p, "rb"))) {
		snprintf(bup_state, sizeof(bup_state), "new (no file, formatted)");
		return;
	}
	n = (long)fread(buf, 1, sizeof(buf), f);
	fclose(f);
	if (bup_valid(buf, n)) {
		snprintf(bup_state, sizeof(bup_state), "loaded %ld bytes", n);
		return;
	}
	snprintf(tmp, sizeof(tmp), "%s.bad", p);
	remove(tmp);
	if (rename(p, tmp))
		remove(p);
	snprintf(bup_state, sizeof(bup_state), "REJECTED (%ld bytes, not a backup RAM image; kept as .srm.bad), formatted", n);
}

static int bup_write(const uint8_t *data)
{
	char p[500], tmp[510];
	FILE *f;
	int ok;
	bup_path(p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	f = fopen(tmp, "wb");
	ok = f && fwrite(data, 1, BUP_SIZE, f) == BUP_SIZE && !fflush(f) && !fsync(fileno(f));
	if (f && fclose(f))
		ok = 0;
	if (ok) {
		remove(p);	/* rename doesn't replace a file on FAT */
		ok = !rename(tmp, p);
	} else if (f)
		remove(tmp);
	return ok;
}

/* force: write if the game wrote to the memory at all since the last write (pause menu); otherwise only when the
 * last write is BUP_EVERY_S old */
static void bup_flush(int force, const char *why)
{
	char p[500];
	int ok;
	OSTime t0 = OSGetSystemTime();
	if (!BupRam || !BupRamWritten || machine_dead)
		return;
	if (!force && bup_last && t0 - bup_last < (OSTime)OSSecondsToTicks(BUP_EVERY_S))
		return;
	bup_last = t0;
	bup_dirty_since = 0;
	BupRamWritten = 0;	/* a write by the game from here on asks for the next file */
	bup_path(p, sizeof(p));
	ok = bup_valid(BupRam, BUP_SIZE) && bup_write(BupRam);	/* never a memory that lost its format mark */
	if (ok)
		memcpy(bup_good, BupRam, BUP_SIZE);
	else
		BupRamWritten = 1;	/* try again later */
	blog("SAVE %s %s at frame %d (%s, %u ms)", ok ? "written" : "write FAILED", p, frame_no, why,
	     (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
}

/* ---- save states: states/<game>.state1 .. .state4 ---- */
static int state_watch;	/* frames left for which the picture hash is logged after a save or load */
static char state_watch_what[24];

static void state_path(int slot, char *out, size_t n)
{
	snprintf(out, n, HOME_DIR "/states/%s.state%d", game_name, slot);
}

int state_slot_used(int slot)
{
	char p[500];
	struct stat st;
	state_path(slot, p, sizeof(p));
	return stat(p, &st) == 0 && st.st_size > 0;
}

/* written to <state>.new, then renamed over the old state, so a failed write keeps the old one */
int state_save_slot(int slot)
{
	size_t n = retro_serialize_size();
	void *buf = n ? malloc(n) : NULL;
	char p[500], tmp[510];
	FILE *f = NULL;
	int ok;
	state_path(slot, p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	ok = buf && retro_serialize(buf, n) && (f = fopen(tmp, "wb")) && fwrite(buf, 1, n, f) == n;
	if (f && fclose(f))
		ok = 0;
	free(buf);
	if (!ok) {
		if (f)
			remove(tmp);
		blog("STATE save FAILED: %s (%u bytes)", p, (unsigned)n);
		toast("State %d NOT saved", slot);
		return 0;
	}
	remove(p);	/* rename doesn't replace a file on FAT */
	if (rename(tmp, p)) {
		blog("STATE save FAILED: rename to %s", p);
		toast("State %d NOT saved", slot);
		return 0;
	}
	blog("STATE saved slot %d after frame %d: %s (%u bytes)", slot, frame_no, p, (unsigned)n);
	state_watch = 8;
	snprintf(state_watch_what, sizeof(state_watch_what), "save%d", slot);
	toast("State %d saved", slot);
	return 1;
}

static int state_load_file(const char *p, const char *what)
{
	FILE *f = fopen(p, "rb");
	long n;
	void *buf;
	int ok;
	if (!f) {
		blog("STATE load FAILED: no %s", p);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = n > 0 ? malloc(n) : NULL;
	ok = buf && fread(buf, 1, n, f) == (size_t)n && retro_unserialize(buf, n);
	fclose(f);
	free(buf);
	blog("STATE %s %s after frame %d: %s (%ld bytes)", what, ok ? "loaded" : "load FAILED", frame_no, p, n);
	if (ok) {
		state_watch = 8;
		snprintf(state_watch_what, sizeof(state_watch_what), "%s", what);
		present_skip = STALE_FRAMES;
	}
	return ok;
}

int state_load_slot(int slot)
{
	char p[500], what[16];
	int ok;
	state_path(slot, p, sizeof(p));
	snprintf(what, sizeof(what), "load%d", slot);
	if (!state_slot_used(slot)) {
		blog("STATE load: no state in slot %d", slot);
		toast("No state in slot %d", slot);
		return 0;
	}
	ok = state_load_file(p, what);
	toast(ok ? "State %d loaded" : "State %d NOT loaded", slot);
	return ok;
}

void player_reset_game(void)
{
	/* the core loads the backup RAM file again at a reset: write what the game saved first; a crashed machine's
	 * memory is not written, so it starts again from the last good file */
	if (!machine_dead)
		bup_flush(1, "reset");
	machine_dead = 0;
	retro_reset();
	if (BupRam)
		memcpy(bup_good, BupRam, BUP_SIZE);
	blog("game: reset");
}

int player_running(void)
{
	static int gone;
	if (!gone && !WHBProcIsRunning()) {
		gone = 1;
		present_freeze();	/* no GX2 drawing while the system takes the foreground */
	}
	return !gone;
}

/* ---- the cartridge for a game: its setting, or with "auto" by the product number in the disc header, read the
 * way the core reads it for its game info (gameinfo.c GameInfoFromPath: only while no game is loaded) ---- */
typedef struct {
	char system[17], company[17], itemnum[11], version[7], date[11], cdinfo[9], region[11], peripheral[17], gamename[113];
} game_info;
extern int GameInfoFromPath(const char *filename, game_info *info);

static const char *cart_for_game(int g)
{
	static game_info gi;
	const char *name = NULL, *cart;
	memset(&gi, 0, sizeof(gi));
	if (!GameInfoFromPath(games[g], &gi) || strncmp(gi.system, "SEGA SEGASATURN", 15)) {
		blog("cart: no Saturn disc header read from %s", games[g]);
		gi.itemnum[0] = 0;
	}
	gi.itemnum[10] = 0;
	cart = cart_db_lookup(gi.itemnum, &name);
	if (strcmp(cfg_cart, "auto")) {
		blog("cart: product %s: %s (set for this game; auto would be %s)", gi.itemnum[0] ? gi.itemnum : "?", cfg_cart, cart);
		return cfg_cart;
	}
	if (!name) cart = "4M_ram";	/* not in the list: the 4 MB cartridge, so a game that wants one starts; the
					 * game's Cartridge setting overrides it */
	blog("cart: product %s: %s (auto%s%s)", gi.itemnum[0] ? gi.itemnum : "?", cart, name ? ": " : ", not in the list",
	     name ? name : "");
	return cart;
}

/* ---- one game, until the player leaves it ---- */
enum { END_TO_LIST, END_QUIT_MENU, END_QUIT_COMBO, END_EXIT_FRAMES, END_SYSTEM, END_LOAD_FAILED };
static const char *const end_names[] = { "back to the game list", "pause menu quit", "minus+plus", "exit_frames", "system", "load failed" };
static int exit_frames_left;	/* exit_frames counts game frames over the whole launch */

static int play(int g)
{
	struct retro_game_info info;
	struct retro_system_av_info av;
	OSTime t0, period, t_win, next_due, t_frame_end;
	uint32_t prev_all = 0, win_frames = 0, win_late = 0, tot_late = 0;
	uint32_t base_under, base_drops, base_waited, win_under, win_drops, under_frame_end;
	int held = 0;
	const char *cart;
	uint32_t win_max_us = 0, win_over33 = 0, late_run = 0, win_late_run = 0;
	uint32_t io_calls0 = wiiu_fs_read_calls;
	uint64_t io_ticks0 = wiiu_fs_read_ticks;
	uint32_t base_sub = present_thr_submitted, base_drawn = present_thr_drawn, base_dropped = present_thr_dropped;
	uint64_t work_us = 0, win_work_us = 0;
	unsigned shots_seen = input_shots;
	double fps;
	int end = -1, i;

	snprintf(game_name, sizeof(game_name), "%s", names[g]);
	settings_load_game(g);
	cart = cart_for_game(g);
	set_opt("yabause_addon_cartridge", cart);
	core_defaults();
	frame_no = -1;
	dupes = 0;
	audio_frames = 0;
	vsum = ahash = 0x811c9dc5u;
	vhash_last = 0;
	blog("game: %s cart=%s padmap=%s threads=%s sh2_block=%d", games[g], cart, pads_padmap ? "separate" : "shared",
	     get_opt("yabause_numthreads"), sh2_block);
	bup_recover();
	machine_dead = 0;
	bup_last = bup_dirty_since = 0;
	present_skip = 0;
	toast_text[0] = 0;
	toast_until = 0;
	want_keep = cfg_shot_every || n_cfg_shots;
	want_hash = want_keep || cfg_hash_every;	/* also the frame handed over while the game or a state loads */
	memset(&info, 0, sizeof(info));
	info.path = games[g];
	t0 = OSGetSystemTime();
	if (!retro_load_game(&info)) {
		blog("ERROR load failed: %s", games[g]);
		return END_LOAD_FAILED;
	}
	ui_hide();	/* the launcher's loading note */
	retro_get_system_av_info(&av);
	fps = av.timing.fps > 1.0 ? av.timing.fps : 60.0;
	blog("loaded %s in %u ms: %ux%u fps=%.3f rate=%.0f fsraw=%d", names[g], (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0),
	     av.geometry.base_width, av.geometry.base_height, fps, av.timing.sample_rate, wiiu_fsraw_state);
	if (BupRam)
		memcpy(bup_good, BupRam, BUP_SIZE);
	blog("machine: region %s (disc region id %u), video %s %.0f Hz, cartridge %s, backup RAM %s, SMPC memory (language, "
	     "clock set flag): not kept by the core, zero at every start, clock = %s", retro_get_region() == RETRO_REGION_PAL ? "PAL" : "NTSC",
	     (unsigned)Cs2GetRegionID(), fps > 55.0 ? "NTSC" : "PAL", fps, cart, bup_state, cfg_fixedtime ? "fixed (test)" : "the console's");
	/* both Saturn ports: a standard digital pad */
	retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
	retro_set_controller_port_device(1, cfg_port2 ? RETRO_DEVICE_JOYPAD : RETRO_DEVICE_NONE);
	frame_no = 0;
	input_swallow_held();	/* the A that chose the game */
	prev_all = input_all;
	if (cfg_loadstate[0]) {
		char p[500];
		snprintf(p, sizeof(p), HOME_DIR "/states/%s", cfg_loadstate);
		state_load_file(p, "test");
	}
	if (cfg_audiodump[0] && !audio_file) {
		char p[500];
		snprintf(p, sizeof(p), HOME_DIR "/shots/%s", cfg_audiodump);
		audio_file = fopen(p, "wb");
		snprintf(p, sizeof(p), HOME_DIR "/shots/%s.frames", cfg_audiodump);
		audio_counts = fopen(p, "w");
	}

	period = (OSTime)(OSSecondsToTicks(1) / fps);
	t_win = t_frame_end = OSGetSystemTime();
	next_due = t_win + period;
	base_under = win_under = under_frame_end = audio_ax_underruns_total;
	base_drops = win_drops = audio_ax_drops_total;
	base_waited = audio_ax_waited_ms;

	while (end < 0) {
		uint32_t pressed, waited0;
		OSTime t1;
		uint32_t us;
		if (!player_running()) {
			end = END_SYSTEM;
			break;
		}
		input_read();
		pressed = input_all & ~prev_all;
		prev_all = input_all;
		if (input_quit_hold >= 60) {
			end = END_QUIT_COMBO;
			break;
		}
		if (machine_dead == 1) {	/* once */
			machine_dead = 2;
			blog("machine: the emulated Saturn hit an invalid opcode at frame %d: no saves from here on", frame_no);
			toast("The Saturn has crashed: HOME, then Reset or the game list");
		}
		if (pressed & PB_HOME) {
			int r;
			toast_until = 0;	/* the menu takes the overlay */
			bup_flush(1, "pause menu");
			r = menu_ingame(names[g]);
			if (r == MENU_TO_LIST)
				end = END_TO_LIST;
			else if (r == MENU_QUIT)
				end = !player_running() ? END_SYSTEM : END_QUIT_MENU;
			if (end >= 0)
				break;
			prev_all = input_all;	/* the button that closed the menu is not a new press */
			input_swallow_held();
			input_read();
			held = 1;
		}
		if ((input_all & PB_MINUS) && (pressed & PB_L))
			state_save_slot(1);
		if ((input_all & PB_MINUS) && (pressed & PB_R))
			state_load_slot(1);
		toast_tick();
		if (held || shots_seen != input_shots) {
			/* after the pause menu or a screenshot hold: the sound ran dry meanwhile and the clock moved on;
			 * neither counts as the game being late */
			OSTime now = OSGetSystemTime();
			uint32_t d = audio_ax_underruns_total - under_frame_end;
			held = 0;
			shots_seen = input_shots;
			base_under += d;
			win_under += d;
			t_win += now - t_frame_end;
			next_due = now + period;
		}

		want_hash = want_keep || state_watch > 0 || cfg_hash_every;
		audio_this_frame = 0;
		waited0 = audio_ax_waited_ms;
		t0 = OSGetSystemTime();
		retro_run();
		t1 = OSGetSystemTime();
		frame_no++;
		vsum = (vsum ^ vhash_last) * 0x01000193u;
		if (audio_counts)
			fprintf(audio_counts, "%u\n", (unsigned)audio_this_frame);
		/* the emulation's own time for the frame: without the wait for the audio clock */
		us = (uint32_t)OSTicksToMicroseconds(t1 - t0);
		us -= (audio_ax_waited_ms - waited0) * 1000u < us ? (audio_ax_waited_ms - waited0) * 1000u : us;
		if (cfg_work[frame_no & 1] && us < (uint32_t)cfg_work[frame_no & 1] * 1000u) {	/* test_work: spin */
			OSTime until = OSGetSystemTime() + OSMicrosecondsToTicks((uint32_t)cfg_work[frame_no & 1] * 1000u - us);
			while (OSGetSystemTime() < until)
				;
			us = (uint32_t)cfg_work[frame_no & 1] * 1000u;
		}
		if (us > win_max_us)
			win_max_us = us;
		if (us > 33333)
			win_over33++;
		work_us += us;
		win_work_us += us;
		win_frames++;
		if (us > (uint32_t)(1e6 / fps)) {
			win_late++;
			tot_late++;
			if (++late_run > win_late_run)
				win_late_run = late_run;
		} else
			late_run = 0;
		if (!audio_ok) {	/* no AX: a timer paces the frames, without catching up after a slow stretch */
			OSTime now = OSGetSystemTime();
			if (now < next_due)
				OSSleepTicks(next_due - now);
			else if (now - next_due > 4 * period)
				next_due = now;
			next_due += period;
		}

		if (cfg_bupdirty && (frame_no == cfg_bupdirty || frame_no == 2 * cfg_bupdirty) && BupRam) {
			BupRamWritten = 1;
			blog("test_bupdirty: backup RAM marked as written at frame %d", frame_no);
		}
		if (BupRamWritten) {
			OSTime now = OSGetSystemTime();
			if (!bup_dirty_since)
				bup_dirty_since = now;
			if (now - bup_dirty_since >= (OSTime)OSSecondsToTicks(BUP_SETTLE_S))
				bup_flush(0, "in game");
		}
		if (input_log)
			port_log();
		if (cfg_audiodump[0] && (frame_no <= 8 || frame_no % 600 == 0))
			blog("AUDIO f=%d samples_this_frame=%u total=%u per_frame=%.3f", frame_no, (unsigned)audio_this_frame,
			     (unsigned)audio_frames, (double)audio_frames / frame_no);
		if (cfg_hash_every && frame_no % cfg_hash_every == 0)
			blog("FRAME %s f=%d vhash=%08x vsum=%08x ahash=%08x %ux%u", game_name, frame_no, vhash_last, vsum, ahash, last_w, last_h);
		if (state_watch > 0) {
			blog("STATEHASH %s +%d f=%d vhash=%08x", state_watch_what, 9 - state_watch, frame_no, vhash_last);
			state_watch--;
		}
		if (cfg_shot_every && frame_no % cfg_shot_every == 0)
			write_shot();
		for (i = 0; i < n_cfg_shots; i++)
			if (cfg_shots[i] == frame_no)
				write_shot();
		if (win_frames >= 600) {
			double secs = OSTicksToMicroseconds(OSGetSystemTime() - t_win) / 1e6;
			char st[300] = "";
			if (audio_ok)
				audio_ax_stats(st, sizeof(st));
			/* late: frames over one frame time; late_run: the longest row of them; over33: frames over two
			 * frame times; io: disc and file reads in the window (calls, ms: part of the work) */
			blog("PACE %s f=%d frames=%u fps=%.2f late=%u late_run=%u over33=%u work_ms=%.2f work_max=%.1f io=%u/%ums "
			     "underruns=%u drops=%u%s", game_name, frame_no,
			     (unsigned)win_frames, win_frames / secs, (unsigned)win_late, (unsigned)win_late_run, (unsigned)win_over33,
			     win_work_us / 1000.0 / win_frames, win_max_us / 1000.0, (unsigned)(wiiu_fs_read_calls - io_calls0),
			     (unsigned)OSTicksToMilliseconds((OSTime)(wiiu_fs_read_ticks - io_ticks0)),
			     (unsigned)(audio_ax_underruns_total - win_under), (unsigned)(audio_ax_drops_total - win_drops), st);
			win_max_us = win_over33 = win_late_run = 0;
			io_calls0 = wiiu_fs_read_calls;
			io_ticks0 = wiiu_fs_read_ticks;
			t_win = OSGetSystemTime();
			win_frames = win_late = 0;
			win_work_us = 0;
			win_under = audio_ax_underruns_total;
			win_drops = audio_ax_drops_total;
		}
		if (exit_frames_left > 0 && --exit_frames_left == 0)
			end = END_EXIT_FRAMES;
		under_frame_end = audio_ax_underruns_total;
		t_frame_end = OSGetSystemTime();
	}
	blog("PACE_TOTAL %s frames=%d late=%u work_ms=%.2f audio_underruns=%u audio_drops=%u audio_wait_ms=%u dupes=%u "
	     "audio_samples=%u (%.2f per frame) present submitted=%u drawn=%u dropped=%u", game_name, frame_no, (unsigned)tot_late,
	     frame_no ? work_us / 1000.0 / frame_no : 0.0, (unsigned)(audio_ax_underruns_total - base_under),
	     (unsigned)(audio_ax_drops_total - base_drops), (unsigned)(audio_ax_waited_ms - base_waited), dupes,
	     (unsigned)audio_frames, frame_no ? (double)audio_frames / frame_no : 0.0,
	     (unsigned)(present_thr_submitted - base_sub), (unsigned)(present_thr_drawn - base_drawn),
	     (unsigned)(present_thr_dropped - base_dropped));
	if (audio_file) {
		fclose(audio_file);
		audio_file = NULL;
	}
	if (audio_counts) {
		fclose(audio_counts);
		audio_counts = NULL;
	}
	toast_text[0] = 0;
	toast_until = 0;
	retro_unload_game();	/* the core writes the backup RAM (saves/<game>.srm) here too */
	if (machine_dead) {	/* that was the crashed machine's memory: the last good image goes back */
		int ok = bup_write(bup_good);
		blog("SAVE %s: the machine had crashed, backup RAM file put back to its last good image", ok ? "restored" : "restore FAILED");
		machine_dead = 0;
	}
	frame_no = -1;
	present_blank();
	blog("game: closed %s (%s)", names[g], end_names[end]);
	return end;
}

int main(int argc, char **argv)
{
	const char *exit_path = "launcher HOME";
	char message[200] = "";
	int i, system_exit = 0;
	(void)argc;
	(void)argv;

	WHBProcInit();
	log_wiiu_open();
	read_config();
	log_wiiu_net(cfg_netwait);
	blog("yabause player start: %s build=%s main=%08x", PLAYER_VERSION, PLAYER_BUILD, (unsigned)(uintptr_t)main);
	for (i = 0; i < n_cfg_note; i++)
		blog("%s", cfg_note[i]);
	mkdir("fs:/vol/external01/wiiu", 0777);
	mkdir(HOME_DIR, 0777);
	mkdir(HOME_DIR "/games", 0777);
	mkdir(sys_dir, 0777);
	mkdir(save_dir, 0777);
	mkdir(HOME_DIR "/states", 0777);
	mkdir(HOME_DIR "/gamecfg", 0777);
	if (cfg_shot_every || n_cfg_shots || cfg_audiodump[0])
		mkdir(HOME_DIR "/shots", 0777);

	/* the core's own defaults, then config.txt's yabause_ keys (read above) win */
	{
		static const char *const def[][2] = {
			{ "yabause_frameskip", "disabled" }, { "yabause_force_hle_bios", "disabled" },
			{ "yabause_addon_cartridge", "none" }, { "yabause_multitap_port1", "disabled" },
			{ "yabause_multitap_port2", "disabled" }, { "yabause_numthreads", "4" },
		};
		for (i = 0; i < (int)(sizeof(def) / sizeof(def[0])); i++)
			if (!get_opt(def[i][0]))
				set_opt(def[i][0], def[i][1]);
	}
	settings_load_global();
	blog("settings: padmap=%s (%s)", pads_padmap ? "separate" : "shared",
	     pads_padmap ? "GamePad is player 1, controller 1 is player 2" : "GamePad and controller 1 are player 1, controller 2 is player 2");
	input_init();
	if (cfg_test_input[0])
		input_load_script(cfg_test_input);
	exit_frames_left = cfg_exit_frames;

	codegen_wiiu_register();	/* the recompiler's code memory; this thread runs the emulation */
	core_defaults();
	retro_set_environment(environment);
	retro_set_video_refresh(video_refresh);
	retro_set_audio_sample(audio_sample);
	retro_set_audio_sample_batch(audio_batch);
	retro_set_input_poll(input_poll);
	retro_set_input_state(input_state);
	retro_init();

	/* HOME opens our own menu: the system's HOME overlay would need GX2 released by the present thread (core 0)
	 * while ProcUI calls back on this one */
	OSEnableHomeButtonMenu(FALSE);
	present_ok = present_thread_start(0);
	blog("present: GX2 thread on core 0 %s", present_ok ? "up" : "FAILED");
	audio_ok = audio_ax_init();
	audio_ax_pace = 1;	/* the audio clock paces the emulation */
	blog("audio: AX %s; rate rule %d, queue %u samples", audio_ok ? "up, pacing by the audio clock" : "FAILED (no sound, timer pacing)",
	     audio_ax_law, audio_ax_high);

	for (;;) {
		int g = menu_launcher(cfg_autostart, message), end;
		cfg_autostart[0] = 0;	/* once */
		message[0] = 0;
		if (g < 0) {
			system_exit = !player_running();
			exit_path = system_exit ? "system" : "launcher HOME";
			break;
		}
		end = play(g);
		if (end == END_LOAD_FAILED) {
			snprintf(message, sizeof(message), "Could not start %s", names[g]);
			continue;
		}
		if (end != END_TO_LIST) {
			system_exit = end == END_SYSTEM;
			exit_path = end_names[end];
			break;
		}
	}
	retro_deinit();
	ui_hide();
	blog("PLAYER_DONE exit=%s", exit_path);
	blog("CEMU_RUN_DONE");	/* Cemu has no Wii U Menu to go to: the test driver stops it here */

	/* exit order (wiiu-battery-safety-note): ask for the Wii U Menu, keep serving ProcUI until it says exit, and
	 * only then let the GX2 thread shut down and stop AX */
	present_freeze();
	if (!system_exit) {
		SYSLaunchMenu();
		while (WHBProcIsRunning())
			OSSleepTicks(OSMillisecondsToTicks(100));
	}
	present_thread_exit();
	if (audio_ok)
		audio_ax_shutdown();
	blog("PLAYER_EXIT clean (ProcUI done, GX2 and AX down)");
	log_wiiu_close();
	WHBProcShutdown();
	return 0;
}
