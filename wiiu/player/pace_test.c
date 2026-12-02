/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* Pacing test for the Yabause Wii U player (x86, no Wii U needed):
 *   gcc -O2 -I../common pace_test.c -lm -o pace_test && ./pace_test
 * A model of audio_ax.c (the ring the emulator writes to, the AX frame callback every 3 ms, voices that stop on an
 * underrun and start again, the emulator's wait when the queue is full) driven by the real rate rules of
 * ../common/audio_law.h, with given per-frame work times. Time is simulated in 0.1 ms steps, so the result is the
 * same on every run. For each pattern and each law: frames per second, underruns, the mean and lowest play rate,
 * and the most frames emulated in any 100 ms (a fast-forward burst would show there).
 * fps, underruns and rates are taken after the first two seconds (the start fills the queue once).
 * Exit status 1 if law 1 misses what it must do: 60.00 fps, no underrun and full rate for work that fits within
 * the queue's reach (patterns marked "must hold"), and never more than 12 frames in 100 ms (6 are real time, the
 * rest is the queue being filled once: the whole catch-up budget). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "audio_law.h"

#define STEP_MS 0.1
#define BLOCK 64
#define SPF 735		/* samples per emulated frame: 44100 / 60 */

typedef struct {
	const char *name;
	int must_hold;		/* law 1 must give 60.00 fps and 0 underruns */
	int n;			/* frames */
	double (*work)(int i);	/* ms of work for frame i */
} pattern;

static double w_alt(int i) { return i & 1 ? 3.0 : 20.0; }
static double w_light(int i) { (void)i; return 7.3; }
static double w_hitch(int i) { return i % 30 == 29 ? 45.0 : 5.0; }
static double w_run3(int i) { return i % 12 < 3 ? 26.0 : 4.0; }		/* three late frames in a row, then light ones */
static double w_stretch(int i) { return i % 600 < 300 ? 4.0 : (i & 1 ? 4.0 : 40.0); }	/* 5 s light, 5 s too slow (22 ms mean) */
static double w_slow(int i) { (void)i; return 33.3; }			/* a 30 fps game */
static double w_slow_fast(int i) { return i < 300 ? 33.3 : 3.0; }	/* a slow stretch ends */

static const pattern patterns[] = {
	{ "alternating 20 ms / 3 ms", 1, 1800, w_alt },
	{ "steady 7.3 ms (light screen)", 1, 1800, w_light },
	{ "5 ms with a 45 ms frame every 30", 1, 1800, w_hitch },
	{ "3 frames of 26 ms in every 12, else 4 ms", 1, 1800, w_run3 },
	{ "5 s light, 5 s alternating 40 / 4 ms (too slow)", 0, 1800, w_stretch },
	{ "steady 33.3 ms (30 fps game)", 0, 900, w_slow },
	{ "300 frames of 33.3 ms, then 3 ms", 0, 1200, w_slow_fast },
};

typedef struct { double fps, mean_speed, min_speed; int underruns, burst; } result;

static result run(const pattern *p, int law, unsigned high)
{
	double t = 0, q = 0, speed = 1.0, next_cb = 3.0, speed_sum = 0, t_tail = 0;
	int playing = 0, underruns = 0, speed_n = 0, i, burst = 0, fill = 0, i_tail = 0;
	static double frame_t[4000];
	result r;
	memset(&r, 0, sizeof(r));
	r.min_speed = 1.0;
#define ADVANCE(ms) do { double left = (ms); while (left > 1e-9) { double d = left < STEP_MS ? left : STEP_MS; \
		left -= d; t += d; if (playing) { q -= 44.1 * speed * d; if (q < 0) q = 0; } \
		while (t >= next_cb) { next_cb += 3.0; if (playing) { \
			if (q < AUDIO_MIN_QUEUED) { playing = 0; underruns++; } else { \
				speed = audio_law_step(law, (float)speed, audio_law_want(law, (unsigned)q, high)); \
				if (t > 2000.0) { speed_sum += speed; speed_n++; if (speed < r.min_speed) r.min_speed = speed; } } } } } } while (0)
	for (i = 0; i < p->n; i++) {
		ADVANCE(p->work(i));
		fill += SPF;
		while (fill >= BLOCK) {	/* audio_ax.c write_block: 64 samples at a time, waiting for room */
			int k;
			if (!playing && q >= audio_law_start(law))
				playing = 1;
			for (k = 0; k < 50 && playing && q + BLOCK > high; k++)
				ADVANCE(1.0);
			if (q + BLOCK <= high)
				q += BLOCK;	/* else: dropped */
			fill -= BLOCK;
			if (!playing && q >= audio_law_start(law))
				playing = 1;
		}
		frame_t[i] = t;
		if (t <= 2000.0) {
			t_tail = t;
			i_tail = i;
			underruns = 0;
		}
	}
	for (i = 0; i < p->n; i++) {	/* most frames within 100 ms */
		int j = i;
		while (j < p->n && frame_t[j] - frame_t[i] < 100.0)
			j++;
		if (j - i > burst)
			burst = j - i;
	}
	r.fps = (p->n - 1 - i_tail) / ((t - t_tail) / 1000.0);
	r.mean_speed = speed_n ? speed_sum / speed_n : 1.0;
	r.underruns = underruns;
	r.burst = burst;
	return r;
}

int main(void)
{
	unsigned i;
	int law, bad = 0;
	printf("%-48s %-6s %7s %9s %10s %9s %s\n", "work per frame", "law", "fps", "underruns", "mean rate", "min rate", "max frames/100 ms");
	for (i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++)
		for (law = 0; law <= 1; law++) {
			result r = run(&patterns[i], law, audio_law_high(law));
			const char *verdict = "";
			if (law == 1) {
				int ok = r.burst <= 12;
				if (patterns[i].must_hold)
					ok = ok && fabs(r.fps - 60.0) < 0.06 && r.underruns == 0 && r.min_speed > 0.999;
				verdict = ok ? "  ok" : "  FAILED";
				bad |= !ok;
			}
			printf("%-48s %-6s %7.2f %9d %10.3f %9.3f %6d%s\n", law ? "" : patterns[i].name, law ? "new" : "old", r.fps,
			       r.underruns, r.mean_speed, r.min_speed, r.burst, verdict);
		}
	printf(bad ? "PACE TEST FAILED\n" : "PACE TEST PASSED\n");
	return bad;
}
