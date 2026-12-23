#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsIODiag.h>
#include <visapi.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcUiFont.h"
#include "DoomDisplay4PPC30.h"
#include "DoomInput4PPC30.h"
#include "DoomTouch4PPC30.h"

/*
 * 4PPC30.101G-23B DOOM Display Backend.
 * Shares the PpcHalDisplay 1024x600 backbuffer and VC handle (no duplicate 2.4 MB buffer).
 * Fast ARM path writes 16-pixel dirty spans via VFPv3 64-byte bursts straight to DMA pHwFB
 * with on-demand pVncFB updates and a translucent touch controller overlay + HMI return pill.
 */

enum
{
	DOOM_SRC_W = 320U,
	DOOM_SRC_H = 200U,
	DOOM_LCD_W = PPC_LCD_W,
	DOOM_LCD_H = PPC_LCD_H,
	DOOM_LCD_PITCH_BYTES = PPC_LCD_PITCH_BYTES,
	DOOM_DISP_BACKEND_NONE = 0U,
	DOOM_DISP_BACKEND_DIRECT = 1U,
	DOOM_DISP_BACKEND_VC4 = 2U
};

static sVCBitmap s_doom_bmp;
static VCHANDLE s_vc_handle = 0UL;
static unsigned char s_is_arsim = 1U;
static unsigned char s_frame_dirty = 0U;
static unsigned char s_has_frame = 0U;
static unsigned long s_ticks_since_blit = 0UL;
static unsigned short s_last_scale = 0U;
static const unsigned long *s_last_src = 0;
static unsigned char s_need_bg_clear = 0U;

static const unsigned char *s_last_indexed = 0;
static unsigned long s_cached_pal32[256];
static unsigned char s_has_indexed = 0U;
static unsigned char s_prev_indexed[DOOM_SRC_W * DOOM_SRC_H];
static unsigned long s_prev_pal32[256];
static unsigned char s_prev_valid = 0U;
static int s_last_swap_rb = -1;
static unsigned long s_frames_since_full = 0UL;
static unsigned long s_last_upscale_us = 0UL;
static unsigned long s_last_blit_api_us = 0UL;
static unsigned char s_fast_gc_active = 0U;
static unsigned char s_gc_fail_step = 0U;
#if defined(__arm__)
static unsigned long s_row_buf[960] __attribute__((aligned(64)));
#endif
static unsigned char s_hw_fb_active = 0U;
static unsigned char s_prev_vnc_connected = 0U;
static unsigned long s_last_overlay_rev = 0UL;
static unsigned char s_last_pad_vis = 255U;

static unsigned long convert_pixel(unsigned long argb, int swap_rb)
{
	unsigned long p = argb | 0xFF000000UL;
	if (swap_rb != 0)
	{
		p = (p & 0xFF00FF00UL) |
			((p & 0x00FF0000UL) >> 16) |
			((p & 0x000000FFUL) << 16);
	}
	return p;
}

static unsigned short resolve_scale(void)
{
	unsigned short sc = gDoomInput.nScale;
	if ((sc == 1U) || (sc == 2U) || (sc == 3U))
	{
		return sc;
	}
	return 3U;
}

static unsigned char is_btn_visible(unsigned int idx, unsigned char pad_vis)
{
	if (pad_vis != 0U)
	{
		return 1U;
	}
	return ((idx == DOOM_TBTN_MENU) || (idx == DOOM_TBTN_PAD) || (idx == DOOM_TBTN_HMI)) ? 1U : 0U;
}

static void dim_touch_row_scale3(unsigned long *row_buf, unsigned long src_y,
	unsigned char pad_vis, unsigned long span_x0, unsigned long span_x1)
{
	unsigned long ly0 = src_y * 3UL;
	unsigned long ly1 = ly0 + 2UL;
	unsigned int count = 0U;
	const doom_touch_btn_t *btns;
	unsigned int i;

	if ((ly1 < 9UL) || ((ly0 > 47UL) && (ly1 < 268UL)) || (ly0 > 495UL))
	{
		return;
	}

	btns = DoomTouch_GetButtons(&count);
	for (i = 0U; i < count; i++)
	{
		const doom_touch_btn_t *b = &btns[i];
		unsigned long bx0;
		unsigned long bx1;
		unsigned long k;
		unsigned long k_end;

		if (is_btn_visible(i, pad_vis) == 0U)
		{
			continue;
		}
		if ((ly1 < (unsigned long)b->y) || (ly0 >= (unsigned long)(b->y + b->h)))
		{
			continue;
		}
		bx0 = (unsigned long)b->x;
		bx1 = (unsigned long)(b->x + b->w);
		if (bx0 < span_x0) bx0 = span_x0;
		if (bx1 > span_x1) bx1 = span_x1;
		if (bx0 >= bx1) continue;

		k = bx0 - 32UL;
		k_end = bx1 - 32UL;
		for (; k < k_end; k++)
		{
			row_buf[k] = ((row_buf[k] >> 1) & 0x007F7F7FUL) | 0xFF000000UL;
		}
	}
}

static void draw_touch_overlay_frames(unsigned long *fb, unsigned long fb_w, unsigned long fb_h,
	int swap_rb, unsigned long vis_mask, unsigned char pad_vis)
{
	unsigned int count = 0U;
	const doom_touch_btn_t *btns;
	unsigned long sidebar_bg = convert_pixel(0xFF10151CUL, swap_rb);
	unsigned long orange = convert_pixel(0xFFFF7900UL, swap_rb);
	unsigned long fire_idle = convert_pixel(0xFFFF5A1FUL, swap_rb);
	unsigned long slate_border = convert_pixel(0xFF8EA4B8UL, swap_rb);
	unsigned long hub_border = convert_pixel(0xFF4A5A6AUL, swap_rb);
	unsigned long white = convert_pixel(0xFFFFFFFFUL, swap_rb);
	unsigned long idle_text = convert_pixel(0xFFE8F0F8UL, swap_rb);
	unsigned long fire_text = convert_pixel(0xFFFF9A40UL, swap_rb);
	unsigned int i;

	if ((fb == 0) || (fb_w != DOOM_LCD_W) || (fb_h != DOOM_LCD_H))
	{
		return;
	}

	btns = DoomTouch_GetButtons(&count);
	for (i = 0U; i < count; i++)
	{
		const doom_touch_btn_t *b = &btns[i];
		unsigned long bx = (unsigned long)b->x;
		unsigned long by = (unsigned long)b->y;
		unsigned long bw = (unsigned long)b->w;
		unsigned long bh = (unsigned long)b->h;
		unsigned char active;
		unsigned long border_col;
		unsigned long border_w;
		unsigned long fg_col;
		unsigned long y;
		unsigned long x;

		if (is_btn_visible(i, pad_vis) == 0U)
		{
			continue;
		}
		if (((bx + bw) > fb_w) || ((by + bh) > fb_h))
		{
			continue;
		}

		active = ((vis_mask & (1UL << i)) != 0UL) ? 1U : 0U;
		if (active != 0U)
		{
			border_col = orange;
			border_w = 3UL;
			fg_col = white;
		}
		else if (b->style == 1U)
		{
			border_col = fire_idle;
			border_w = 2UL;
			fg_col = fire_text;
		}
		else if (b->style == 2U)
		{
			border_col = orange;
			border_w = 2UL;
			fg_col = idle_text;
		}
		else
		{
			border_col = slate_border;
			border_w = 2UL;
			fg_col = idle_text;
		}

		if (bx < 32UL)
		{
			unsigned long x_end = ((bx + bw) < 32UL) ? (bx + bw) : 32UL;
			for (y = by; y < (by + bh); y++)
			{
				unsigned long *row = fb + (y * fb_w);
				for (x = bx; x < x_end; x++) row[x] = sidebar_bg;
			}
		}
		if ((bx + bw) > 992UL)
		{
			unsigned long x_start = (bx > 992UL) ? bx : 992UL;
			for (y = by; y < (by + bh); y++)
			{
				unsigned long *row = fb + (y * fb_w);
				for (x = x_start; x < (bx + bw); x++) row[x] = sidebar_bg;
			}
		}

		for (y = 0UL; y < bh; y++)
		{
			unsigned long *row = fb + ((by + y) * fb_w) + bx;
			unsigned char is_outer_h = ((y < border_w) || (y >= (bh - border_w))) ? 1U : 0U;
			unsigned char is_glow_h = ((active != 0U) &&
				(((y >= border_w) && (y < (border_w + 3UL))) ||
				 ((y >= (bh - border_w - 3UL)) && (y < (bh - border_w))))) ? 1U : 0U;
			if (is_outer_h != 0U)
			{
				for (x = 0UL; x < bw; x++) row[x] = border_col;
			}
			else if (is_glow_h != 0U)
			{
				for (x = 0UL; x < bw; x++) row[x] = orange;
			}
			else
			{
				for (x = 0UL; x < border_w; x++)
				{
					row[x] = border_col;
					row[bw - 1UL - x] = border_col;
				}
			}
		}

		PpcUiFont_DrawTextCentered(fb, fb_w, fb_h,
			(signed long)bx, (signed long)by, (signed long)bw, (signed long)bh,
			b->label, 2UL, fg_col);
	}

	if (pad_vis != 0U)
	{
		unsigned long hx = 92UL;
		unsigned long hy = 344UL;
		unsigned long hw = 72UL;
		unsigned long hh = 72UL;
		unsigned long *top = fb + (hy * fb_w) + hx;
		unsigned long *bot = fb + ((hy + hh - 1UL) * fb_w) + hx;
		unsigned long x;
		unsigned long y;

		for (x = 0UL; x < hw; x++)
		{
			top[x] = hub_border;
			bot[x] = hub_border;
		}
		for (y = 1UL; y < (hh - 1UL); y++)
		{
			unsigned long *row = fb + ((hy + y) * fb_w) + hx;
			row[0] = hub_border;
			row[hw - 1UL] = hub_border;
		}
		for (x = 32UL; x <= 40UL; x++)
		{
			fb[((hy + 35UL) * fb_w) + hx + x] = hub_border;
			fb[((hy + 36UL) * fb_w) + hx + x] = hub_border;
		}
		for (y = 32UL; y <= 40UL; y++)
		{
			fb[((hy + y) * fb_w) + hx + 35UL] = hub_border;
			fb[((hy + y) * fb_w) + hx + 36UL] = hub_border;
		}
	}
}

static void draw_br_ppc30_badge(unsigned long *fb, unsigned long fb_w, unsigned long fb_h,
	unsigned short scale, int swap_rb)
{
	unsigned long ps = (scale >= 3U) ? 3UL : ((scale == 2U) ? 2UL : 1UL);
	unsigned long gh = 7UL * ps;
	unsigned long pitch = 6UL * ps;
	unsigned long text_w = (9UL * pitch) - ps;
	unsigned long pad_x = 4UL * ps;
	unsigned long pad_y = 3UL * ps;
	unsigned long accent_w = 2UL * ps;
	unsigned long border = (ps > 1UL) ? (ps - 1UL) : 1UL;
	unsigned long badge_w = accent_w + pad_x + text_w + pad_x;
	unsigned long badge_h = pad_y + gh + pad_y;
	unsigned long margin_x = 4UL * ps;
	unsigned long margin_y = 3UL * ps;
	unsigned long bx;
	unsigned long by;
	unsigned long bg_col = convert_pixel(0xFF12161CUL, swap_rb);
	unsigned long orange_col = convert_pixel(0xFFFF7900UL, swap_rb);
	unsigned long white_col = convert_pixel(0xFFFFFFFFUL, swap_rb);
	unsigned long y;
	unsigned long x;

	if ((fb == 0) || (fb_w <= (badge_w + margin_x)) || (fb_h <= (badge_h + margin_y)))
	{
		return;
	}
	bx = fb_w - badge_w - margin_x;
	by = margin_y;

	for (y = 0UL; y < badge_h; y++)
	{
		unsigned long *row = fb + ((by + y) * fb_w) + bx;
		unsigned char is_hborder = ((y < border) || (y >= (badge_h - border))) ? 1U : 0U;
		for (x = 0UL; x < badge_w; x++)
		{
			if ((is_hborder != 0U) || (x < accent_w) || (x >= (badge_w - border)))
			{
				row[x] = orange_col;
			}
			else
			{
				row[x] = bg_col;
			}
		}
	}
	PpcUiFont_DrawText(fb, fb_w, fb_h,
		(signed long)(bx + accent_w + pad_x), (signed long)(by + pad_y),
		"B&R", ps, orange_col);
	PpcUiFont_DrawText(fb, fb_w, fb_h,
		(signed long)(bx + accent_w + pad_x + (4UL * pitch)), (signed long)(by + pad_y),
		"PPC30", ps, white_col);
}

static void render_indexed_band_scale3(unsigned long *fb, const unsigned char *src,
	const unsigned long *pal32, unsigned long y_min, unsigned long y_max, int swap_rb)
{
	unsigned long sw_pal[256];
	const unsigned long *pal = pal32;
	unsigned char pad_vis = DoomInput_IsTouchPadVisible();
	unsigned long vis_mask = DoomInput_GetTouchVisualMask();
	unsigned long y;
	unsigned long x;
	unsigned long i;

	if (swap_rb != 0)
	{
		for (i = 0UL; i < 256UL; i++) sw_pal[i] = convert_pixel(pal32[i], 1);
		pal = sw_pal;
	}

	for (y = y_min; y <= y_max; y++)
	{
		const unsigned char *srow = src + (y * DOOM_SRC_W);
		unsigned long *d0_start = fb + ((y * 3UL) * DOOM_LCD_W) + 32UL;
		unsigned long *d0 = d0_start;
		unsigned long *d1 = d0_start + DOOM_LCD_W;
		unsigned long *d2 = d1 + DOOM_LCD_W;
		for (x = 0UL; x < DOOM_SRC_W; x += 4UL)
		{
			unsigned long p0 = pal[srow[x]];
			unsigned long p1 = pal[srow[x + 1UL]];
			unsigned long p2 = pal[srow[x + 2UL]];
			unsigned long p3 = pal[srow[x + 3UL]];
			d0[0] = p0; d0[1] = p0; d0[2] = p0;
			d0[3] = p1; d0[4] = p1; d0[5] = p1;
			d0[6] = p2; d0[7] = p2; d0[8] = p2;
			d0[9] = p3; d0[10] = p3; d0[11] = p3;
			d0 += 12;
		}
		dim_touch_row_scale3(d0_start, y, pad_vis, 32UL, 992UL);
		memcpy(d1, d0_start, 960UL * sizeof(unsigned long));
		memcpy(d2, d0_start, 960UL * sizeof(unsigned long));
	}

	draw_touch_overlay_frames(fb, DOOM_LCD_W, DOOM_LCD_H, swap_rb, vis_mask, pad_vis);
	draw_br_ppc30_badge(fb, DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
}

static void render_indexed_to_fb(unsigned long *fb, const unsigned char *src,
	const unsigned long *pal32, unsigned short scale, int swap_rb)
{
	unsigned long sw_pal[256];
	const unsigned long *pal = pal32;
	unsigned long y;
	unsigned long x;
	unsigned long i;

	if (swap_rb != 0)
	{
		for (i = 0UL; i < 256UL; i++) sw_pal[i] = convert_pixel(pal32[i], 1);
		pal = sw_pal;
	}

	if (scale == 3U)
	{
		render_indexed_band_scale3(fb, src, pal32, 0UL, DOOM_SRC_H - 1UL, swap_rb);
		s_doom_bmp.iWidth = (signed long)DOOM_LCD_W;
		s_doom_bmp.iHeight = (signed long)DOOM_LCD_H;
	}
	else if (scale == 2U)
	{
		unsigned long out_w = DOOM_SRC_W * 2UL;
		for (y = 0UL; y < DOOM_SRC_H; y++)
		{
			const unsigned char *srow = src + (y * DOOM_SRC_W);
			unsigned long *d0 = fb + ((y * 2UL) * out_w);
			unsigned long *d1 = d0 + out_w;
			for (x = 0UL; x < DOOM_SRC_W; x += 4UL)
			{
				unsigned long p0 = pal[srow[x]];
				unsigned long p1 = pal[srow[x + 1UL]];
				unsigned long p2 = pal[srow[x + 2UL]];
				unsigned long p3 = pal[srow[x + 3UL]];
				d0[0] = p0; d0[1] = p0;
				d0[2] = p1; d0[3] = p1;
				d0[4] = p2; d0[5] = p2;
				d0[6] = p3; d0[7] = p3;
				d0 += 8;
			}
			d0 = fb + ((y * 2UL) * out_w);
			memcpy(d1, d0, out_w * sizeof(unsigned long));
		}
		s_doom_bmp.iWidth = (signed long)out_w;
		s_doom_bmp.iHeight = (signed long)(DOOM_SRC_H * 2UL);
		draw_br_ppc30_badge(fb, out_w, DOOM_SRC_H * 2UL, 2U, swap_rb);
	}
	else
	{
		for (i = 0UL; i < (DOOM_SRC_W * DOOM_SRC_H); i++) fb[i] = pal[src[i]];
		s_doom_bmp.iWidth = (signed long)DOOM_SRC_W;
		s_doom_bmp.iHeight = (signed long)DOOM_SRC_H;
		draw_br_ppc30_badge(fb, DOOM_SRC_W, DOOM_SRC_H, 1U, swap_rb);
	}
}

static void render_upscaled_to_fb(unsigned long *fb, const unsigned long *src,
	unsigned short scale, int swap_rb)
{
	unsigned long y;
	unsigned long x;
	unsigned long out_w;

	if (scale == 3U)
	{
		for (y = 0UL; y < DOOM_SRC_H; y++)
		{
			const unsigned long *srow = src + (y * DOOM_SRC_W);
			unsigned long *d0 = fb + ((y * 3UL) * DOOM_LCD_W) + 32UL;
			unsigned long *d1 = d0 + DOOM_LCD_W;
			unsigned long *d2 = d1 + DOOM_LCD_W;
			for (x = 0UL; x < DOOM_SRC_W; x++)
			{
				unsigned long p = convert_pixel(srow[x], swap_rb);
				unsigned long dx = x * 3UL;
				d0[dx] = p;
				d0[dx + 1UL] = p;
				d0[dx + 2UL] = p;
			}
			memcpy(d1, d0, 960UL * sizeof(unsigned long));
			memcpy(d2, d0, 960UL * sizeof(unsigned long));
		}
		s_doom_bmp.iWidth = (signed long)DOOM_LCD_W;
		s_doom_bmp.iHeight = (signed long)DOOM_LCD_H;
		draw_br_ppc30_badge(fb, DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
	}
	else if (scale == 2U)
	{
		out_w = DOOM_SRC_W * 2UL;
		for (y = 0UL; y < DOOM_SRC_H; y++)
		{
			const unsigned long *srow = src + (y * DOOM_SRC_W);
			unsigned long *d0 = fb + ((y * 2UL) * out_w);
			unsigned long *d1 = d0 + out_w;
			for (x = 0UL; x < DOOM_SRC_W; x++)
			{
				unsigned long p = convert_pixel(srow[x], swap_rb);
				unsigned long dx = x * 2UL;
				d0[dx] = p;
				d0[dx + 1UL] = p;
			}
			memcpy(d1, d0, out_w * sizeof(unsigned long));
		}
		s_doom_bmp.iWidth = (signed long)out_w;
		s_doom_bmp.iHeight = (signed long)(DOOM_SRC_H * 2UL);
		draw_br_ppc30_badge(fb, out_w, DOOM_SRC_H * 2UL, 2U, swap_rb);
	}
	else
	{
		for (y = 0UL; y < (DOOM_SRC_W * DOOM_SRC_H); y++) fb[y] = convert_pixel(src[y], swap_rb);
		s_doom_bmp.iWidth = (signed long)DOOM_SRC_W;
		s_doom_bmp.iHeight = (signed long)DOOM_SRC_H;
		draw_br_ppc30_badge(fb, DOOM_SRC_W, DOOM_SRC_H, 1U, swap_rb);
	}
}

static int ensure_vc_handle(void)
{
	unsigned long *fb = PpcHalDisp_GetBackBuffer();
	s_vc_handle = (VCHANDLE)PpcHalDisp_GetVcHandle();
	if (s_vc_handle == 0UL)
	{
		return 0;
	}
	s_doom_bmp.vpInternalData = 0UL;
	s_doom_bmp.vpData = (unsigned long)fb;
	s_doom_bmp.iBPP = 32;
	s_doom_bmp.iWidth = (signed long)DOOM_LCD_W;
	s_doom_bmp.iHeight = (signed long)DOOM_LCD_H;
	s_doom_bmp.ulFlags = 0UL;
	return 1;
}

#if defined(__arm__)
typedef unsigned long (*gc_void_fn)(void *pGC);
typedef unsigned long (*gc_u32_fn)(void *pGC, unsigned long arg1);
typedef unsigned long (*gc_draw_blit_color_fn)(
	void *pGC, const void *pSrcData,
	signed long destX, signed long destY,
	signed long destW, signed long destH,
	signed long srcW, signed long srcH,
	unsigned long srcBpp);
typedef unsigned long (*disp_get_info_fn)(void *pDrv, unsigned long *pInfo);

typedef struct
{
	unsigned long pObj;
	unsigned long *pHwFB;
	unsigned long *pVncFB;
	unsigned long *vnc_drv;
	unsigned long *vnc_node;
	unsigned char vnc_connected;
} arm_disp_targets_t;

static int is_valid_code_ptr(unsigned long addr)
{
	return ((addr >= 0x10000UL) && ((addr & 3UL) == 0UL)) ? 1 : 0;
}

static unsigned short try_gc_fast_blit(const void *pixels,
	signed long dest_x, signed long dest_y,
	signed long w, signed long h, signed long src_w)
{
	const unsigned char *va;
	const unsigned char *vh;
	unsigned long *pGC;
	unsigned long pObj;
	unsigned long rc;

	if ((s_vc_handle < 0x10000UL) || ((s_vc_handle & 3UL) != 0UL)) { s_gc_fail_step = 1U; return 1U; }
	va = (const unsigned char *)s_vc_handle;
	if (*(const unsigned long *)(va + 0x000) != 0xDEADAFFEUL) { s_gc_fail_step = 2U; return 1U; }
	vh = *(const unsigned char *const *)(va + 0x108);
	if ((vh == 0) || ((unsigned long)vh < 0x10000UL) || (((unsigned long)vh & 3UL) != 0UL)) { s_gc_fail_step = 3U; return 1U; }
	if ((*(const unsigned long *)(vh + 0x000) != 0xDEADAFFEUL) ||
		(*(const unsigned long *)(vh + 0x10c) != 0x88CCFFAAUL)) { s_gc_fail_step = 4U; return 1U; }
	if ((vh[0x103] != 0U) || (vh[0x104] == 0U)) { s_gc_fail_step = 5U; return 1U; }
	pGC = *(unsigned long *const *)(vh + 0x138);
	if ((pGC == 0) || ((unsigned long)pGC < 0x10000UL) || (((unsigned long)pGC & 3UL) != 0UL)) { s_gc_fail_step = 6U; return 1U; }
	pObj = pGC[0];
	if ((pObj < 0x10000UL) || (pObj != ((unsigned long)pGC - 0x14UL))) { s_gc_fail_step = 7U; return 1U; }
	if ((*(const unsigned long *)(pObj + 0x228) != (DOOM_LCD_W - 1UL)) ||
		(*(const unsigned long *)(pObj + 0x22c) != (DOOM_LCD_H - 1UL))) { s_gc_fail_step = 8U; return 1U; }
	if ((is_valid_code_ptr(pGC[0x45]) == 0) ||
		(is_valid_code_ptr(pGC[0x08]) == 0) ||
		(is_valid_code_ptr(pGC[0x0e]) == 0) ||
		(is_valid_code_ptr(pGC[0x15]) == 0) ||
		(is_valid_code_ptr(pGC[0x18]) == 0) ||
		(is_valid_code_ptr(pGC[0x19]) == 0)) { s_gc_fail_step = 9U; return 1U; }

	(void)((gc_void_fn)pGC[0x45])(pGC);
	(void)((gc_void_fn)pGC[0x08])(pGC);
	(void)((gc_void_fn)pGC[0x0e])(pGC);
	(void)((gc_u32_fn)pGC[0x18])(pGC, 1UL);
	rc = ((gc_draw_blit_color_fn)pGC[0x15])(pGC, pixels, dest_x, dest_y, w, h, src_w, h, 32UL);
	(void)((gc_void_fn)pGC[0x19])(pGC);
	if (rc == 0UL)
	{
		s_gc_fail_step = 0U;
		return 0U;
	}
	s_gc_fail_step = 10U;
	return 1U;
}

static int resolve_arm_display_targets(arm_disp_targets_t *out)
{
	const unsigned char *va;
	const unsigned char *vh;
	unsigned long *pGC;
	unsigned long pObj;
	unsigned long *node;
	unsigned int count = 0U;

	memset(out, 0, sizeof(*out));
	if ((s_vc_handle < 0x10000UL) || ((s_vc_handle & 3UL) != 0UL)) return 0;
	va = (const unsigned char *)s_vc_handle;
	if (*(const unsigned long *)(va + 0x000) != 0xDEADAFFEUL) return 0;
	vh = *(const unsigned char *const *)(va + 0x108);
	if ((vh == 0) || ((unsigned long)vh < 0x10000UL) || (((unsigned long)vh & 3UL) != 0UL)) return 0;
	if ((*(const unsigned long *)(vh + 0x000) != 0xDEADAFFEUL) ||
		(*(const unsigned long *)(vh + 0x10c) != 0x88CCFFAAUL)) return 0;
	if ((vh[0x103] != 0U) || (vh[0x104] == 0U)) return 0;
	pGC = *(unsigned long *const *)(vh + 0x138);
	if ((pGC == 0) || ((unsigned long)pGC < 0x10000UL) || (((unsigned long)pGC & 3UL) != 0UL)) return 0;
	pObj = pGC[0];
	if ((pObj < 0x10000UL) || (pObj != ((unsigned long)pGC - 0x14UL))) return 0;
	if ((*(const unsigned long *)(pObj + 0x228) != (DOOM_LCD_W - 1UL)) ||
		(*(const unsigned long *)(pObj + 0x22c) != (DOOM_LCD_H - 1UL))) return 0;

	out->pObj = pObj;
	node = *(unsigned long *const *)(pObj + 0x23c);
	while ((node != 0) && (count < 8U))
	{
		unsigned long *drv;
		if (((unsigned long)node < 0x10000UL) || (((unsigned long)node & 3UL) != 0UL)) break;
		count++;
		drv = (unsigned long *)node[0];
		if ((node[2] != 0UL) && (drv != 0) &&
			((unsigned long)drv >= 0x10000UL) && (((unsigned long)drv & 3UL) == 0UL) &&
			(drv[0] >= 0x10000UL) && ((drv[0] & 3UL) == 0UL))
		{
			if ((drv[0] == ((unsigned long)drv - 0x14UL)) && (is_valid_code_ptr(drv[2]) != 0))
			{
				unsigned long info[20];
				unsigned long rc;
				memset(info, 0, sizeof(info));
				rc = ((disp_get_info_fn)drv[2])(drv, info);
				if ((rc == 0UL) &&
					(info[0] == (DOOM_LCD_W - 1UL)) &&
					(info[1] == (DOOM_LCD_H - 1UL)) &&
					(info[2] == DOOM_LCD_PITCH_BYTES) &&
					(info[4] == 32UL) &&
					(info[12] == 0xC8D9UL) &&
					(info[5] >= 0x10000UL) && ((info[5] & 3UL) == 0UL) &&
					(info[6] == node[1]))
				{
					out->pHwFB = (unsigned long *)info[5];
					node = (unsigned long *)node[8];
					continue;
				}
			}
			if ((out->pVncFB == 0) &&
				(node[1] >= 0x10000UL) && ((node[1] & 3UL) == 0UL) &&
				(is_valid_code_ptr(drv[4]) != 0))
			{
				out->pVncFB = (unsigned long *)node[1];
				out->vnc_drv = drv;
				out->vnc_node = node;
				out->vnc_connected = (*(const unsigned char *)(drv[0] + 0xc20) != 0U) ? 1U : 0U;
			}
		}
		node = (unsigned long *)node[8];
	}
	return (out->pHwFB != 0) ? 1 : 0;
}

static unsigned short try_direct_hwfb_present_scale3(const unsigned char *src,
	const unsigned long *pal32, int swap_rb, unsigned char force_full, int *did_blit)
{
	arm_disp_targets_t tgt;
	unsigned long sw_pal[256];
	const unsigned long *pal = pal32;
	unsigned short st;
	unsigned char vnc_just_connected;
	unsigned char is_full;
	unsigned char any_changed = 0U;
	unsigned long y_last = 0UL;
	unsigned long cur_rev = DoomInput_GetOverlayRev();
	unsigned char pad_vis = DoomInput_IsTouchPadVisible();
	unsigned long vis_mask = DoomInput_GetTouchVisualMask();
	unsigned char ovr_changed = ((cur_rev != s_last_overlay_rev) || (pad_vis != s_last_pad_vis)) ? 1U : 0U;
	unsigned long y;
	unsigned long i;
	unsigned long t_w0;

	st = VA_Saccess(1, s_vc_handle);
	if (st != 0U) return st;

	if (resolve_arm_display_targets(&tgt) == 0)
	{
		(void)VA_Srelease(1, s_vc_handle);
		return 1U;
	}

	vnc_just_connected = ((tgt.vnc_connected != 0U) && (s_prev_vnc_connected == 0U)) ? 1U : 0U;
	s_prev_vnc_connected = tgt.vnc_connected;

	is_full = ((force_full != 0U) ||
		(vnc_just_connected != 0U) ||
		(s_prev_valid == 0U) ||
		(s_last_scale != 3U) ||
		(swap_rb != s_last_swap_rb) ||
		(memcmp(s_prev_pal32, pal32, sizeof(s_prev_pal32)) != 0) ||
		(pad_vis != s_last_pad_vis) ||
		(s_frames_since_full >= 150UL)) ? 1U : 0U;

	if (swap_rb != 0)
	{
		for (i = 0UL; i < 256UL; i++) sw_pal[i] = convert_pixel(pal32[i], 1);
		pal = sw_pal;
	}

	t_w0 = DoomInput_GetTicksUs();

	if (is_full != 0U)
	{
		unsigned long *wb = gPpcUi.WebActive ? PpcHalDisp_GetBackBuffer() : 0;
		for (y = 0UL; y < DOOM_LCD_H; y++)
		{
			unsigned long *hrow = tgt.pHwFB + (y * DOOM_LCD_W);
			memset(hrow, 0, 32UL * sizeof(unsigned long));
			memset(hrow + 992UL, 0, 32UL * sizeof(unsigned long));
			if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0))
			{
				unsigned long *vrow = tgt.pVncFB + (y * DOOM_LCD_W);
				memset(vrow, 0, 32UL * sizeof(unsigned long));
				memset(vrow + 992UL, 0, 32UL * sizeof(unsigned long));
			}
			if (wb != 0)
			{
				unsigned long *wrow = wb + (y * DOOM_LCD_W);
				memset(wrow, 0, 32UL * sizeof(unsigned long));
				memset(wrow + 992UL, 0, 32UL * sizeof(unsigned long));
			}
		}
	}

	for (y = 0UL; y < DOOM_SRC_H; y++)
	{
		const unsigned char *srow = src + (y * DOOM_SRC_W);
		unsigned char *prow = s_prev_indexed + (y * DOOM_SRC_W);
		unsigned long b = 0UL;
		unsigned long dy_base;
		unsigned long *h0;
		unsigned long *v0 = 0;

		if ((is_full == 0U) && (memcmp(srow, prow, DOOM_SRC_W) == 0)) continue;

		any_changed = 1U;
		y_last = y;
		dy_base = (y * 3UL) * DOOM_LCD_W;
		h0 = tgt.pHwFB + dy_base;
		if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0)) v0 = tgt.pVncFB + dy_base;

		while (b < 20UL)
		{
			unsigned long b_start;
			unsigned long b_end;
			unsigned long sx_start;
			unsigned long sx_end;
			unsigned long sx;
			unsigned long *dp;
			unsigned long span_off_px;
			unsigned long span_bytes;
			const unsigned long *sp_buf;

			if (is_full == 0U)
			{
				while (b < 20UL)
				{
					const unsigned long *sw = (const unsigned long *)(srow + (b * 16UL));
					const unsigned long *pw = (const unsigned long *)(prow + (b * 16UL));
					if ((sw[0] != pw[0]) || (sw[1] != pw[1]) || (sw[2] != pw[2]) || (sw[3] != pw[3])) break;
					b++;
				}
				if (b >= 20UL) break;
			}
			b_start = b;
			b++;
			if (is_full != 0U)
			{
				b_end = 19UL;
				b = 20UL;
			}
			else
			{
				while (b < 20UL)
				{
					const unsigned long *sw = (const unsigned long *)(srow + (b * 16UL));
					const unsigned long *pw = (const unsigned long *)(prow + (b * 16UL));
					if ((sw[0] == pw[0]) && (sw[1] == pw[1]) && (sw[2] == pw[2]) && (sw[3] == pw[3])) break;
					b++;
				}
				b_end = b - 1UL;
			}

			sx_start = b_start * 16UL;
			sx_end = (b_end + 1UL) * 16UL;
			dp = s_row_buf + (b_start * 48UL);
			sp_buf = dp;
			for (sx = sx_start; sx < sx_end; sx += 4UL)
			{
				unsigned long p0 = pal[srow[sx]];
				unsigned long p1 = pal[srow[sx + 1UL]];
				unsigned long p2 = pal[srow[sx + 2UL]];
				unsigned long p3 = pal[srow[sx + 3UL]];
				dp[0] = p0; dp[1] = p0; dp[2] = p0;
				dp[3] = p1; dp[4] = p1; dp[5] = p1;
				dp[6] = p2; dp[7] = p2; dp[8] = p2;
				dp[9] = p3; dp[10] = p3; dp[11] = p3;
				dp += 12;
			}

			span_off_px = 32UL + (b_start * 48UL);
			span_bytes = (b_end - b_start + 1UL) * 192UL;
			dim_touch_row_scale3(s_row_buf, y, pad_vis, span_off_px,
				span_off_px + ((b_end - b_start + 1UL) * 48UL));
			PpcHalDisp_FastBurstCopy64(h0 + span_off_px, sp_buf, span_bytes);
			PpcHalDisp_FastBurstCopy64(h0 + DOOM_LCD_W + span_off_px, sp_buf, span_bytes);
			PpcHalDisp_FastBurstCopy64(h0 + (DOOM_LCD_W * 2UL) + span_off_px, sp_buf, span_bytes);

			if (v0 != 0)
			{
				PpcHalDisp_FastBurstCopy64(v0 + span_off_px, sp_buf, span_bytes);
				PpcHalDisp_FastBurstCopy64(v0 + DOOM_LCD_W + span_off_px, sp_buf, span_bytes);
				PpcHalDisp_FastBurstCopy64(v0 + (DOOM_LCD_W * 2UL) + span_off_px, sp_buf, span_bytes);
			}
			if (gPpcUi.WebActive != 0)
			{
				unsigned long *w0 = PpcHalDisp_GetBackBuffer() + dy_base;
				PpcHalDisp_FastBurstCopy64(w0 + span_off_px, sp_buf, span_bytes);
				PpcHalDisp_FastBurstCopy64(w0 + DOOM_LCD_W + span_off_px, sp_buf, span_bytes);
				PpcHalDisp_FastBurstCopy64(w0 + (DOOM_LCD_W * 2UL) + span_off_px, sp_buf, span_bytes);
			}
		}
		memcpy(prow, srow, DOOM_SRC_W);
	}

	if ((any_changed != 0U) || (ovr_changed != 0U))
	{
		draw_touch_overlay_frames(tgt.pHwFB, DOOM_LCD_W, DOOM_LCD_H, swap_rb, vis_mask, pad_vis);
		if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0))
		{
			draw_touch_overlay_frames(tgt.pVncFB, DOOM_LCD_W, DOOM_LCD_H, swap_rb, vis_mask, pad_vis);
		}
		if (gPpcUi.WebActive != 0)
		{
			draw_touch_overlay_frames(PpcHalDisp_GetBackBuffer(), DOOM_LCD_W, DOOM_LCD_H, swap_rb, vis_mask, pad_vis);
		}
	}
	draw_br_ppc30_badge(tgt.pHwFB, DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
	if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0))
	{
		draw_br_ppc30_badge(tgt.pVncFB, DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
	}
	if (gPpcUi.WebActive != 0)
	{
		draw_br_ppc30_badge(PpcHalDisp_GetBackBuffer(), DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
	}

	if ((tgt.vnc_connected != 0U) && ((any_changed != 0U) || (ovr_changed != 0U)) && (tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
	{
		signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
		signed long saved[4];
		saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
		dirty[0] = 0;
		dirty[1] = 0;
		dirty[2] = (signed long)(DOOM_LCD_W - 1UL);
		dirty[3] = ((is_full != 0U) || (ovr_changed != 0U)) ? (signed long)(DOOM_LCD_H - 1UL) : (signed long)((y_last * 3UL) + 2UL);
		(void)((gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
		dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
	}

	s_last_overlay_rev = cur_rev;
	s_last_pad_vis = pad_vis;
	s_last_upscale_us = 0UL;
	s_last_blit_api_us = DoomInput_GetTicksUs() - t_w0;
	(void)VA_Srelease(1, s_vc_handle);

	if (any_changed != 0U)
	{
		memcpy(s_prev_pal32, pal32, sizeof(s_prev_pal32));
		s_prev_valid = 1U;
		s_last_scale = 3U;
		s_last_swap_rb = swap_rb;
		s_frames_since_full = (is_full != 0U) ? 0UL : (s_frames_since_full + 1UL);
		s_ticks_since_blit = 0UL;
		s_frame_dirty = 0U;
		s_hw_fb_active = 1U;
		s_fast_gc_active = 1U;
		gDoom.DirectFbActive = 1;
		gDoom.DisplayError = 0U;
		gDoom.DisplayWidth = (unsigned short)DOOM_LCD_W;
		gDoom.DisplayHeight = (unsigned short)DOOM_LCD_H;
		gDoom.DisplayBpp = 32U;
		if (did_blit != 0) *did_blit = 1;
	}
	return 0U;
}
#endif

static unsigned short try_vc4_blit(const unsigned long *src, unsigned short scale, int swap_rb)
{
	unsigned long *fb = PpcHalDisp_GetBackBuffer();
	unsigned short st;
	signed long dest_x;
	signed long dest_y;

	if (ensure_vc_handle() == 0)
	{
		gDoom.DisplayError = 100U;
		return 100U;
	}

	st = VA_Saccess(1, s_vc_handle);
	if (st != 0U) return st;

	if (scale != s_last_scale)
	{
		memset(fb, 0, PPC_LCD_FB_BYTES);
		s_last_scale = scale;
		s_need_bg_clear = (scale != 3U) ? 1U : 0U;
	}
	if (s_need_bg_clear != 0U)
	{
		s_doom_bmp.vpData = (unsigned long)fb;
		s_doom_bmp.iWidth = (signed long)DOOM_LCD_W;
		s_doom_bmp.iHeight = (signed long)DOOM_LCD_H;
		(void)VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_doom_bmp, 0, 0, 0, 0, 0, 0, 0UL);
		s_need_bg_clear = 0U;
	}
	render_upscaled_to_fb(fb, src, scale, swap_rb);
	if (scale == 3U) { dest_x = 0; dest_y = 0; gDoom.DisplayWidth = (unsigned short)DOOM_LCD_W; gDoom.DisplayHeight = (unsigned short)DOOM_LCD_H; }
	else if (scale == 2U) { dest_x = (signed long)((DOOM_LCD_W - (DOOM_SRC_W * 2UL)) / 2UL); dest_y = (signed long)((DOOM_LCD_H - (DOOM_SRC_H * 2UL)) / 2UL); gDoom.DisplayWidth = (unsigned short)(DOOM_SRC_W * 2UL); gDoom.DisplayHeight = (unsigned short)(DOOM_SRC_H * 2UL); }
	else { dest_x = (signed long)((DOOM_LCD_W - DOOM_SRC_W) / 2UL); dest_y = (signed long)((DOOM_LCD_H - DOOM_SRC_H) / 2UL); gDoom.DisplayWidth = (unsigned short)DOOM_SRC_W; gDoom.DisplayHeight = (unsigned short)DOOM_SRC_H; }

	st = VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_doom_bmp, dest_x, dest_y, 0, 0, 0, 0, 0UL);
	(void)VA_Srelease(1, s_vc_handle);
	gDoom.DisplayBpp = 32U;
	gDoom.DisplayError = st;
	if (st == 0U)
	{
		s_ticks_since_blit = 0UL;
		s_frame_dirty = 0U;
	}
	return st;
}

static unsigned short try_vc4_blit_indexed(const unsigned char *src,
	const unsigned long *pal32, unsigned short scale, int swap_rb,
	unsigned char force_full, int *did_blit)
{
	unsigned long *fb = PpcHalDisp_GetBackBuffer();
	unsigned short st;
	signed long dest_x;
	signed long dest_y;
	signed long blit_w;
	signed long blit_h;
	const unsigned long *src_ptr;
	unsigned long y_min = 0UL;
	unsigned long y_max = DOOM_SRC_H - 1UL;
	unsigned char is_full;
	unsigned long y;
	unsigned long t_up0;
	unsigned long t_bl0;
	unsigned char used_fast = 0U;
	unsigned long cur_rev;
	unsigned char pad_vis;
	unsigned char ovr_changed;

	if (did_blit != 0) *did_blit = 0;
	if (ensure_vc_handle() == 0)
	{
		gDoom.DisplayError = 100U;
		return 100U;
	}

#if defined(__arm__)
	if ((s_is_arsim == 0U) && (scale == 3U))
	{
		unsigned short hw_st = try_direct_hwfb_present_scale3(src, pal32, swap_rb, force_full, did_blit);
		if (hw_st == 0U) return 0U;
		if (hw_st == 7000U) return hw_st;
		s_hw_fb_active = 0U;
	}
	else
	{
		s_hw_fb_active = 0U;
	}
#endif

	cur_rev = DoomInput_GetOverlayRev();
	pad_vis = DoomInput_IsTouchPadVisible();
	ovr_changed = ((cur_rev != s_last_overlay_rev) || (pad_vis != s_last_pad_vis)) ? 1U : 0U;

	is_full = ((force_full != 0U) ||
		(s_prev_valid == 0U) ||
		(scale != s_last_scale) ||
		(swap_rb != s_last_swap_rb) ||
		(pad_vis != s_last_pad_vis) ||
		(memcmp(s_prev_pal32, pal32, sizeof(s_prev_pal32)) != 0) ||
		(s_frames_since_full >= 150UL)) ? 1U : 0U;

	if (is_full == 0U)
	{
		y_min = DOOM_SRC_H;
		y_max = 0UL;
		for (y = 0UL; y < DOOM_SRC_H; y++)
		{
			unsigned long off = y * DOOM_SRC_W;
			if (memcmp(src + off, s_prev_indexed + off, DOOM_SRC_W) != 0)
			{
				if (y < y_min) y_min = y;
				y_max = y;
			}
		}
		if (y_min > y_max)
		{
			if ((ovr_changed != 0U) && (scale == 3U))
			{
				y_min = 0UL;
				y_max = DOOM_SRC_H - 1UL;
				is_full = 1U;
			}
			else
			{
				return 0U;
			}
		}
	}

	st = VA_Saccess(1, s_vc_handle);
	if (st != 0U) return st;

	if (scale != s_last_scale)
	{
		memset(fb, 0, PPC_LCD_FB_BYTES);
		s_last_scale = scale;
		s_need_bg_clear = (scale != 3U) ? 1U : 0U;
	}
	if (s_need_bg_clear != 0U)
	{
		unsigned short clr_st = 1U;
		draw_br_ppc30_badge(fb, DOOM_LCD_W, DOOM_LCD_H, 3U, swap_rb);
#if defined(__arm__)
		if (s_is_arsim == 0U)
		{
			clr_st = try_gc_fast_blit(fb, 0, 0, (signed long)DOOM_LCD_W, (signed long)DOOM_LCD_H, (signed long)DOOM_LCD_W);
		}
#endif
		if (clr_st != 0U)
		{
			s_doom_bmp.vpData = (unsigned long)fb;
			s_doom_bmp.iWidth = (signed long)DOOM_LCD_W;
			s_doom_bmp.iHeight = (signed long)DOOM_LCD_H;
			(void)VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_doom_bmp, 0, 0, 0, 0, 0, 0, 0UL);
		}
		s_need_bg_clear = 0U;
	}

	t_up0 = DoomInput_GetTicksUs();
	if (scale == 3U)
	{
		/* Clear left/right 32px sidebars inside the shared backbuffer on full paint */
		if (is_full != 0U)
		{
			for (y = 0UL; y < DOOM_LCD_H; y++)
			{
				unsigned long *r = fb + (y * DOOM_LCD_W);
				memset(r, 0, 32UL * sizeof(unsigned long));
				memset(r + 992UL, 0, 32UL * sizeof(unsigned long));
			}
		}
		render_indexed_band_scale3(fb, src, pal32, y_min, y_max, swap_rb);
		dest_x = 0;
		dest_y = (signed long)(y_min * 3UL);
		blit_w = (signed long)DOOM_LCD_W;
		blit_h = (signed long)((y_max - y_min + 1UL) * 3UL);
		src_ptr = &fb[y_min * 3UL * DOOM_LCD_W];
		gDoom.DisplayWidth = (unsigned short)DOOM_LCD_W;
		gDoom.DisplayHeight = (unsigned short)DOOM_LCD_H;
	}
	else if (scale == 2U)
	{
		render_indexed_to_fb(fb, src, pal32, 2U, swap_rb);
		dest_x = (signed long)((DOOM_LCD_W - (DOOM_SRC_W * 2UL)) / 2UL);
		dest_y = (signed long)((DOOM_LCD_H - (DOOM_SRC_H * 2UL)) / 2UL);
		blit_w = (signed long)(DOOM_SRC_W * 2UL);
		blit_h = (signed long)(DOOM_SRC_H * 2UL);
		src_ptr = fb;
		gDoom.DisplayWidth = (unsigned short)blit_w;
		gDoom.DisplayHeight = (unsigned short)blit_h;
	}
	else
	{
		render_indexed_to_fb(fb, src, pal32, 1U, swap_rb);
		dest_x = (signed long)((DOOM_LCD_W - DOOM_SRC_W) / 2UL);
		dest_y = (signed long)((DOOM_LCD_H - DOOM_SRC_H) / 2UL);
		blit_w = (signed long)DOOM_SRC_W;
		blit_h = (signed long)DOOM_SRC_H;
		src_ptr = fb;
		gDoom.DisplayWidth = (unsigned short)blit_w;
		gDoom.DisplayHeight = (unsigned short)blit_h;
	}
	s_last_upscale_us = DoomInput_GetTicksUs() - t_up0;

	t_bl0 = DoomInput_GetTicksUs();
	st = 1U;
#if defined(__arm__)
	if (s_is_arsim == 0U)
	{
		st = try_gc_fast_blit(src_ptr, dest_x, dest_y, blit_w, blit_h, blit_w);
		if (st == 0U) used_fast = 1U;
	}
#endif
	if (st != 0U)
	{
		s_doom_bmp.vpData = (unsigned long)src_ptr;
		s_doom_bmp.iWidth = blit_w;
		s_doom_bmp.iHeight = blit_h;
		st = VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_doom_bmp, dest_x, dest_y, 0, 0, 0, 0, 0UL);
		s_doom_bmp.vpData = (unsigned long)fb;
	}
	(void)VA_Srelease(1, s_vc_handle);
	s_last_blit_api_us = DoomInput_GetTicksUs() - t_bl0;

	s_fast_gc_active = used_fast;
	gDoom.DirectFbActive = (used_fast != 0U) ? 1 : 0;
	gDoom.DisplayBpp = 32U;
	gDoom.DisplayError = st;
	if (st == 0U)
	{
		unsigned long copy_off = y_min * DOOM_SRC_W;
		unsigned long copy_len = (y_max - y_min + 1UL) * DOOM_SRC_W;
		memcpy(s_prev_indexed + copy_off, src + copy_off, copy_len);
		memcpy(s_prev_pal32, pal32, sizeof(s_prev_pal32));
		s_prev_valid = 1U;
		s_last_swap_rb = swap_rb;
		s_last_overlay_rev = cur_rev;
		s_last_pad_vis = pad_vis;
		s_frames_since_full = (is_full != 0U) ? 0UL : (s_frames_since_full + 1UL);
		s_ticks_since_blit = 0UL;
		s_frame_dirty = 0U;
		if (did_blit != 0) *did_blit = 1;
	}
	return st;
}

unsigned long DoomDisplay_GetLastUpscaleUs(void) { return s_last_upscale_us; }
unsigned long DoomDisplay_GetLastBlitApiUs(void) { return s_last_blit_api_us; }
unsigned char DoomDisplay_IsFastGcActive(void) { return s_fast_gc_active; }
unsigned char DoomDisplay_GetGcFailStep(void) { return s_gc_fail_step; }
unsigned char DoomDisplay_IsHwFbActive(void) { return s_hw_fb_active; }
unsigned long DoomDisplay_GetVcHandle(void) { return (unsigned long)PpcHalDisp_GetVcHandle(); }

void DoomDisplay_RequestFullRefresh(void)
{
	s_prev_valid = 0U;
	s_last_pad_vis = 255U;
	s_last_overlay_rev = 0UL;
	s_frame_dirty = 1U;
	s_ticks_since_blit = 999UL;
}

void DoomDisplay_Init(void)
{
	s_vc_handle = 0UL;
	s_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	s_frame_dirty = 0U;
	s_has_frame = 0U;
	s_ticks_since_blit = 0UL;
	s_last_scale = 0U;
	s_last_src = 0;
	s_last_indexed = 0;
	s_has_indexed = 0U;
	s_prev_valid = 0U;
	s_last_swap_rb = -1;
	s_frames_since_full = 0UL;
	s_last_upscale_us = 0UL;
	s_last_blit_api_us = 0UL;
	s_fast_gc_active = 0U;
	s_gc_fail_step = 0U;
	s_hw_fb_active = 0U;
	s_prev_vnc_connected = 0U;
	s_last_overlay_rev = 0UL;
	s_last_pad_vis = 255U;
	s_need_bg_clear = 0U;

	gDoom.DirectFbActive = 0;
	gDoom.DisplayBackend = DOOM_DISP_BACKEND_NONE;
	gDoom.DisplayWidth = 0U;
	gDoom.DisplayHeight = 0U;
	gDoom.DisplayBpp = 32U;
	gDoom.DisplayError = 0U;
	gDoom.VncActive = 0;

	gDoomInput.bForceVc4Draw = 1;
	if (gDoomInput.nScale == 0U)
	{
		gDoomInput.nScale = 3U;
	}
}

void DoomDisplay_Cyclic(void)
{
	unsigned short scale;
	int swap_rb;
	unsigned char pad_vis;
	unsigned char ovr_dirty;
	unsigned char pad_toggled;

	s_ticks_since_blit++;
	if (s_vc_handle == 0UL)
	{
		(void)ensure_vc_handle();
	}
	if ((s_has_frame == 0U) || ((s_has_indexed == 0U) && (s_last_src == 0)))
	{
		return;
	}
	pad_vis = DoomInput_IsTouchPadVisible();
	ovr_dirty = (DoomInput_GetOverlayRev() != s_last_overlay_rev) ? 1U : 0U;
	pad_toggled = (pad_vis != s_last_pad_vis) ? 1U : 0U;
	if ((s_frame_dirty == 0U) && (ovr_dirty == 0U) && (pad_toggled == 0U) &&
		(s_ticks_since_blit < ((s_is_arsim == 0U) ? 100UL : 50UL)))
	{
		return;
	}
	scale = resolve_scale();
	swap_rb = gDoomInput.bSwapRB ? 1 : 0;
	if (s_has_indexed != 0U)
	{
		int did_blit = 0;
		unsigned char force_full = ((s_prev_valid == 0U) || (pad_toggled != 0U) ||
			(s_ticks_since_blit >= ((s_is_arsim == 0U) ? 100UL : 50UL))) ? 1U : 0U;
		(void)try_vc4_blit_indexed(s_last_indexed, s_cached_pal32, scale, swap_rb, force_full, &did_blit);
	}
	else
	{
		(void)try_vc4_blit(s_last_src, scale, swap_rb);
	}
}

void DoomDisplay_Present(const unsigned long *argb_pixels,
	unsigned long width, unsigned long height, unsigned long frame_counter)
{
	unsigned short scale;
	int swap_rb;
	(void)frame_counter;
	if ((argb_pixels == 0) || (width != DOOM_SRC_W) || (height != DOOM_SRC_H)) return;
	s_last_src = argb_pixels;
	s_has_frame = 1U;
	s_frame_dirty = 1U;
	scale = resolve_scale();
	swap_rb = gDoomInput.bSwapRB ? 1 : 0;
	if (try_vc4_blit(argb_pixels, scale, swap_rb) == 0U)
	{
		gDoom.DisplayBackend = DOOM_DISP_BACKEND_VC4;
		gDoom.VncActive = 1;
	}
}

int DoomDisplay_PresentIndexed(const unsigned char *indexed_pixels,
	const unsigned long *pal32, unsigned long width, unsigned long height,
	unsigned long frame_counter)
{
	unsigned short scale;
	int swap_rb;
	int did_blit = 0;
	unsigned char backend = DOOM_DISP_BACKEND_NONE;
	(void)frame_counter;
	if ((indexed_pixels == 0) || (pal32 == 0) ||
		(width != DOOM_SRC_W) || (height != DOOM_SRC_H)) return 0;

	s_last_indexed = indexed_pixels;
	memcpy(s_cached_pal32, pal32, sizeof(s_cached_pal32));
	s_has_indexed = 1U;
	s_has_frame = 1U;
	s_frame_dirty = 1U;

	scale = resolve_scale();
	swap_rb = gDoomInput.bSwapRB ? 1 : 0;

	if (try_vc4_blit_indexed(indexed_pixels, s_cached_pal32, scale, swap_rb, 0U, &did_blit) == 0U)
	{
		backend |= DOOM_DISP_BACKEND_VC4;
		gDoom.VncActive = 1;
	}
	if (s_fast_gc_active != 0U)
	{
		backend |= DOOM_DISP_BACKEND_DIRECT;
	}
	gDoom.DisplayBackend = (unsigned short)backend;
	return did_blit;
}

void DoomDisplay_Exit(void)
{
	s_vc_handle = 0UL;
	s_has_indexed = 0U;
	s_has_frame = 0U;
	s_frame_dirty = 0U;
	s_prev_valid = 0U;
	s_last_swap_rb = -1;
	s_frames_since_full = 0UL;
	s_last_upscale_us = 0UL;
	s_last_blit_api_us = 0UL;
	s_fast_gc_active = 0U;
	s_gc_fail_step = 0U;
	s_hw_fb_active = 0U;
	s_prev_vnc_connected = 0U;
	s_last_overlay_rev = 0UL;
	s_last_pad_vis = 255U;
	gDoom.DirectFbActive = 0;
	gDoom.DisplayBackend = DOOM_DISP_BACKEND_NONE;
}
