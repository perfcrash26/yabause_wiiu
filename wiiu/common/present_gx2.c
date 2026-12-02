/* SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING) */
/* GX2 present for the Wii U frontends: the core's RGB565 frame as one texture on a 4:3 quad, TV and GamePad.
 * Reduced from the pcsx_rearmed Wii U frontend (wiiu_common/present_gx2.c).
 * Two ways to run it:
 * - present_init / present_frame / present_shutdown on the calling thread. WHBGfxBeginRender waits for the
 *   previous swap, so every present snaps the caller's frame time to a multiple of 16.7 ms.
 * - present_thread_start(core): GX2 lives on its own thread, which also does the GX2 init (GX2 is tied to the
 *   core that set it up). present_frame then only copies the frame into a free staging texture and never waits;
 *   the thread draws the newest one and older ones are dropped. present_thread_exit after the ProcUI loop.
 *   The thread also draws the player's menu overlay (present_ui_show, an RGBA picture blended over the whole
 *   screen; from pcsx_rearmed's present_gx2.c) and can drop the game picture (present_blank). */
#include <stdint.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/event.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <gx2/event.h>
#include <gx2/swap.h>
#include <gx2/draw.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/texture.h>
#include <gx2/utils.h>
#include <gx2r/buffer.h>
#include <gx2r/draw.h>
#include <whb/gfx.h>
#include "present_gx2.h"

extern const uint8_t blit_gsh[];

#define TEX_W 1024
#define TEX_H 512

static WHBGfxShaderGroup group;
static GX2RBuffer pos_buf, uv_buf;
#define SLOTS 4	/* one being written, the newest ready one, the one just drawn and the one before it */
static GX2Texture texs[SLOTS];
#define tex texs[0]
static unsigned slot_w[SLOTS], slot_h[SLOTS];
static int slot_ready = -1, slot_cur = -1, slot_prev = -1, slot_busy[SLOTS];
static OSMutex slot_lock;
static OSEvent ev_frame, ev_up, ev_may_exit;
static OSThread gx2_thread;
static volatile int thr_on, thr_stop, thr_ok, thr_done;
volatile uint32_t present_thr_submitted, present_thr_drawn, present_thr_dropped;
static GX2Sampler sampler;
static unsigned uv_w, uv_h;
static int gfx_up, ready;

/* ---- menu overlay: PRESENT_UI_W x PRESENT_UI_H RGBA (0xRRGGBBAA). The caller's buffer is copied into a staging
 * buffer at once; the GX2 thread moves it into the texture before its next draw. ---- */
static GX2Texture ui_tex;
static GX2RBuffer ui_pos_buf, ui_uv_buf;
static uint32_t *ui_stage;
static OSMutex ui_lock;
static volatile unsigned ui_req, ui_done;
static volatile int ui_on, ui_ok, redraw_req, blank_req;
static volatile int frozen, thr_busy;	/* present_freeze: the app is leaving, nothing is drawn any more */

static void ui_init(void)
{
	static const float pos[] = { -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f };
	static const float uv[] = { 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f };
	OSInitMutex(&ui_lock);
	memset(&ui_tex, 0, sizeof(ui_tex));
	ui_tex.surface.width = PRESENT_UI_W;
	ui_tex.surface.height = PRESENT_UI_H;
	ui_tex.surface.depth = 1;
	ui_tex.surface.mipLevels = 1;
	ui_tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	ui_tex.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	ui_tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	ui_tex.surface.use = GX2_SURFACE_USE_TEXTURE;
	ui_tex.viewNumSlices = 1;
	ui_tex.viewNumMips = 1;
	ui_tex.compMap = 0x00010203;
	GX2CalcSurfaceSizeAndAlignment(&ui_tex.surface);
	GX2InitTextureRegs(&ui_tex);
	ui_tex.surface.image = MEMAllocFromDefaultHeapEx(ui_tex.surface.imageSize, ui_tex.surface.alignment);
	ui_stage = MEMAllocFromDefaultHeapEx(PRESENT_UI_W * PRESENT_UI_H * 4, 64);
	if (!ui_tex.surface.image || !ui_stage)
		return;
	memset(ui_tex.surface.image, 0, ui_tex.surface.imageSize);
	ui_pos_buf.flags = ui_uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
					     GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	ui_pos_buf.elemSize = ui_uv_buf.elemSize = 8;
	ui_pos_buf.elemCount = ui_uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&ui_pos_buf) || !GX2RCreateBuffer(&ui_uv_buf))
		return;
	memcpy(GX2RLockBufferEx(&ui_pos_buf, 0), pos, sizeof(pos));
	GX2RUnlockBufferEx(&ui_pos_buf, 0);
	memcpy(GX2RLockBufferEx(&ui_uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&ui_uv_buf, 0);
	ui_ok = 1;
}

/* GX2 thread: take a new overlay picture */
static void ui_serve(void)
{
	unsigned y, pitch = ui_tex.surface.pitch;
	if (!ui_ok || ui_done == ui_req)
		return;
	OSLockMutex(&ui_lock);
	ui_done = ui_req;
	for (y = 0; y < PRESENT_UI_H; y++)
		memcpy((uint32_t *)ui_tex.surface.image + y * pitch, ui_stage + y * PRESENT_UI_W, PRESENT_UI_W * 4);
	OSUnlockMutex(&ui_lock);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, ui_tex.surface.image, ui_tex.surface.imageSize);
}

/* any thread; only with the present thread running. NULL hides the overlay. */
void present_ui_show(const uint32_t *rgba)
{
	if (!ui_ok || !thr_on || frozen)
		return;
	if (rgba) {
		OSLockMutex(&ui_lock);
		memcpy(ui_stage, rgba, PRESENT_UI_W * PRESENT_UI_H * 4);
		ui_req++;
		OSUnlockMutex(&ui_lock);
	}
	ui_on = rgba != NULL;
	redraw_req = 1;
	OSSignalEvent(&ev_frame);
}

/* The app is leaving: from here on the GX2 thread draws nothing (frames and overlays are dropped), so no GX2 call
 * runs while ProcUI hands the foreground back. Waits (up to half a second) for a draw in progress. */
void present_freeze(void)
{
	int i;
	if (!thr_on)
		return;
	frozen = 1;
	for (i = 0; i < 50 && thr_busy; i++)
		OSSleepTicks(OSMillisecondsToTicks(10));
}

/* any thread: the game picture goes black until the next present_frame (a game ended) */
void present_blank(void)
{
	if (!thr_on || frozen)
		return;
	OSLockMutex(&slot_lock);
	slot_ready = -1;	/* a frame not drawn yet is dropped too */
	OSUnlockMutex(&slot_lock);
	blank_req = 1;
	redraw_req = 1;
	OSSignalEvent(&ev_frame);
}

int present_init(void)
{
	static const float pos[] = { -0.75f, -1.0f, 0.75f, -1.0f, 0.75f, 1.0f, -0.75f, 1.0f };   /* 4:3 in 16:9 */
	int k;
	if (!WHBGfxInit())
		return 0;
	gfx_up = 1;
	if (!WHBGfxLoadGFDShaderGroup(&group, 0, blit_gsh))
		return 0;
	WHBGfxInitShaderAttribute(&group, "a_pos", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
	WHBGfxInitShaderAttribute(&group, "a_uv", 1, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
	WHBGfxInitFetchShader(&group);

	pos_buf.flags = uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
				       GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	pos_buf.elemSize = uv_buf.elemSize = 8;
	pos_buf.elemCount = uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&pos_buf) || !GX2RCreateBuffer(&uv_buf))
		return 0;
	memcpy(GX2RLockBufferEx(&pos_buf, 0), pos, sizeof(pos));
	GX2RUnlockBufferEx(&pos_buf, 0);

	for (k = 0; k < (thr_on ? SLOTS : 1); k++) {
		GX2Texture *t = &texs[k];
		memset(t, 0, sizeof(*t));
		t->surface.width = TEX_W;
		t->surface.height = TEX_H;
		t->surface.depth = 1;
		t->surface.mipLevels = 1;
		t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		t->surface.format = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
		t->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		t->surface.use = GX2_SURFACE_USE_TEXTURE;
		t->viewNumSlices = 1;
		t->viewNumMips = 1;
		t->compMap = 0x02010005;	/* RGB565 with red on top: R<-Z, G<-Y, B<-X, A<-1 */
		GX2CalcSurfaceSizeAndAlignment(&t->surface);
		GX2InitTextureRegs(t);
		t->surface.image = MEMAllocFromDefaultHeapEx(t->surface.imageSize, t->surface.alignment);
		if (!t->surface.image)
			return 0;
		memset(t->surface.image, 0, t->surface.imageSize);
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, t->surface.image, t->surface.imageSize);
	}
	GX2InitSampler(&sampler, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
	if (thr_on)
		ui_init();
	ready = 1;
	return 1;
}

/* the edges are pulled in by half a texel so linear filtering does not blend in texels past the picture */
static void set_uv(unsigned w, unsigned h)
{
	float u0 = 0.5f / TEX_W, v0 = 0.5f / TEX_H;
	float u1 = ((float)w - 0.5f) / TEX_W, v1 = ((float)h - 0.5f) / TEX_H;
	float uv[] = { u0, v1, u1, v1, u1, v0, u0, v0 };
	memcpy(GX2RLockBufferEx(&uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&uv_buf, 0);
	uv_w = w;
	uv_h = h;
}

static void draw_quad(GX2Texture *t, GX2RBuffer *posb, GX2RBuffer *uvb)
{
	GX2SetFetchShader(&group.fetchShader);
	GX2SetVertexShader(group.vertexShader);
	GX2SetPixelShader(group.pixelShader);
	GX2RSetAttributeBuffer(posb, 0, posb->elemSize, 0);
	GX2RSetAttributeBuffer(uvb, 1, uvb->elemSize, 0);
	GX2SetPixelTexture(t, group.pixelShader->samplerVars[0].location);
	GX2SetPixelSampler(&sampler, group.pixelShader->samplerVars[0].location);
	GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
}

/* the game picture (t, or none), then the menu overlay blended on top */
static void draw(GX2Texture *t)
{
	WHBGfxClearColor(0, 0, 0, 1);
	if (t)
		draw_quad(t, &pos_buf, &uv_buf);
	if (ui_ok && ui_on) {
		GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
		GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
				   GX2_BLEND_COMBINE_MODE_ADD, FALSE, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
				   GX2_BLEND_COMBINE_MODE_ADD);
		draw_quad(&ui_tex, &ui_pos_buf, &ui_uv_buf);
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
	}
}

/* GX2 reads 16-bit texels little-endian: swap each pixel while copying */
static void copy_frame(GX2Texture *t, const void *data, unsigned w, unsigned h, size_t pitch)
{
	unsigned y;
	for (y = 0; y < h; y++) {
		const uint16_t *src = (const uint16_t *)((const uint8_t *)data + y * pitch);
		uint16_t *dst = (uint16_t *)t->surface.image + y * t->surface.pitch;
		unsigned x;
		for (x = 0; x < w; x++)
			dst[x] = __builtin_bswap16(src[x]);
	}
}

static void render(GX2Texture *t)
{
	WHBGfxBeginRender();	/* waits for the previous swap */
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
	WHBGfxBeginRenderTV();
	draw(t);
	WHBGfxFinishRenderTV();
	WHBGfxBeginRenderDRC();
	draw(t);
	WHBGfxFinishRenderDRC();
	WHBGfxFinishRender();
}

void present_frame(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (!ready || !data || w > TEX_W || h > TEX_H || frozen)
		return;
	if (thr_on) {
		/* emulation thread: a free slot (never the newest ready one or one the GPU may still read) */
		int k, old;
		OSLockMutex(&slot_lock);
		for (k = 0; k < SLOTS; k++)
			if (k != slot_ready && k != slot_cur && k != slot_prev && !slot_busy[k])
				break;
		if (k < SLOTS)
			slot_busy[k] = 1;
		OSUnlockMutex(&slot_lock);
		if (k >= SLOTS) {
			present_thr_dropped++;
			return;
		}
		copy_frame(&texs[k], data, w, h, pitch);
		DCFlushRange(texs[k].surface.image, texs[k].surface.pitch * 2 * h);
		slot_w[k] = w;
		slot_h[k] = h;
		OSLockMutex(&slot_lock);
		old = slot_ready;
		slot_ready = k;
		slot_busy[k] = 0;
		OSUnlockMutex(&slot_lock);
		if (old >= 0)
			present_thr_dropped++;
		present_thr_submitted++;
		OSSignalEvent(&ev_frame);
		return;
	}
	copy_frame(&tex, data, w, h, pitch);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, tex.surface.image, tex.surface.pitch * 2 * h);
	if (w != uv_w || h != uv_h)
		set_uv(w, h);
	render(&tex);
}

/* the app exits next: only GX2 itself is shut down, buffers and textures go with the process */
void present_shutdown(void)
{
	if (!gfx_up)
		return;
	gfx_up = ready = 0;
	WHBGfxShutdown();
}

/* ---- threaded present ---- */
static int gx2_thread_main(int argc, const char **argv)
{
	(void)argc;
	(void)argv;
	thr_ok = present_init();
	OSSignalEvent(&ev_up);
	while (thr_ok && !thr_stop) {
		int d, i, fresh;
		OSWaitEventWithTimeout(&ev_frame, 100000000ull);	/* 100 ms */
		if (thr_stop)
			break;
		if (frozen)
			continue;
		thr_busy = 1;
		if (frozen) {	/* present_freeze came in between: it may be waiting on thr_busy */
			thr_busy = 0;
			continue;
		}
		OSLockMutex(&slot_lock);
		d = slot_ready;
		fresh = d >= 0;
		if (fresh) {
			slot_prev = slot_cur;
			slot_cur = d;
			slot_ready = -1;
			blank_req = 0;
		} else if (blank_req) {
			blank_req = 0;
			slot_cur = -1;	/* black under the menus */
		}
		if (!fresh)
			d = slot_cur;	/* a new overlay over the last picture (or over black) */
		OSUnlockMutex(&slot_lock);
		if (!fresh && !redraw_req) {
			thr_busy = 0;
			continue;
		}
		redraw_req = 0;
		/* let the previous swap finish first, staying responsive to a stop request */
		for (i = 0; i < 200 && !thr_stop; i++) {
			uint32_t swaps, flips;
			OSTime last_flip, last_vsync;
			GX2GetSwapStatus(&swaps, &flips, &last_flip, &last_vsync);
			if (flips >= swaps)
				break;
			OSSleepTicks(OSMillisecondsToTicks(1));
		}
		if (thr_stop)
			break;
		ui_serve();
		if (fresh)
			GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, texs[d].surface.image, texs[d].surface.pitch * 2 * slot_h[d]);
		if (d >= 0 && (slot_w[d] != uv_w || slot_h[d] != uv_h))
			set_uv(slot_w[d], slot_h[d]);
		render(d >= 0 ? &texs[d] : NULL);
		OSLockMutex(&slot_lock);
		slot_prev = -1;	/* WHBGfxBeginRender waited for the swap that showed it */
		OSUnlockMutex(&slot_lock);
		if (fresh)
			present_thr_drawn++;
		thr_busy = 0;
	}
	/* GX2 shuts down only after ProcUI has released the foreground; shutting down earlier hangs the exit */
	OSWaitEvent(&ev_may_exit);
	present_shutdown();
	thr_done = 1;
	return 0;
}

int present_thread_start(int core)
{
	static uint8_t stack[128 * 1024] __attribute__((aligned(16)));
	OSInitMutex(&slot_lock);
	OSInitEvent(&ev_frame, FALSE, OS_EVENT_MODE_AUTO);
	OSInitEvent(&ev_up, FALSE, OS_EVENT_MODE_MANUAL);
	OSInitEvent(&ev_may_exit, FALSE, OS_EVENT_MODE_MANUAL);
	thr_on = 1;
	if (!OSCreateThread(&gx2_thread, gx2_thread_main, 0, NULL, stack + sizeof(stack), sizeof(stack),
			    OSGetThreadPriority(OSGetCurrentThread()),
			    core == 2 ? OS_THREAD_ATTRIB_AFFINITY_CPU2 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1 :
			    OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
		thr_on = 0;
		return 0;
	}
	OSSetThreadName(&gx2_thread, "sat GX2");
	OSResumeThread(&gx2_thread);
	OSWaitEvent(&ev_up);
	return thr_ok;
}

int present_thread_active(void)
{
	return thr_on;
}

/* after the ProcUI loop: let the GX2 thread shut down; wait up to 3 s, never join (a stuck GX2 thread must not
 * block the exit) */
void present_thread_exit(void)
{
	int i;
	if (!thr_on)
		return;
	thr_stop = 1;
	OSSignalEvent(&ev_frame);
	OSSignalEvent(&ev_may_exit);
	for (i = 0; i < 300 && !thr_done; i++)
		OSSleepTicks(OSMillisecondsToTicks(10));
}
