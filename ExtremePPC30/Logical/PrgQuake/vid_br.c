#include <stdlib.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <visapi.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "quakedef.h"
#include "d_local.h"
#include "sys_br.h"
#include "PpcUiFont.h"

/*
 * B&R 4PPC30.101G-23B video driver for WinQuake software renderer.
 * Renders 320x200 8-bit Quake pixels upscaled 3x to 960x600 (centered with 32 px sidebars),
 * streaming 64-byte VFPv3 bursts straight to DMA pHwFB with on-demand pVncFB updates
 * and optional mirroring into gPpcUi.BackBufferAddr when the :8080 web mirror is active.
 */

enum
{
	QVID_SRC_W = 320U,
	QVID_SRC_H = 200U,
	QVID_LCD_W = 1024U,
	QVID_LCD_H = 600U,
	QVID_LCD_PITCH = (QVID_LCD_W * 4U)
};

typedef struct
{
	unsigned short x, y, w, h;
	const char *label;
	unsigned char style;
} q_tbtn_t;

static const q_tbtn_t s_qbtns[16] =
{
	{  12U,   9U,  88U,  39U, "MENU", 2U },
	{ 108U,   9U,  76U,  39U, "PAD",  2U },
	{ 192U,   9U,  72U,  39U, "HMI",  2U },
	{  16U, 268U,  72U,  72U, "\\",   0U },
	{  92U, 268U,  72U,  72U, "^",    0U },
	{ 168U, 268U,  72U,  72U, "/",    0U },
	{  16U, 344U,  72U,  72U, "<",    0U },
	{ 168U, 344U,  72U,  72U, ">",    0U },
	{  16U, 420U,  72U,  72U, "SL",   0U },
	{  92U, 420U,  72U,  72U, "v",    0U },
	{ 168U, 420U,  72U,  72U, "SR",   0U },
	{ 780U, 268U,  88U,  72U, "RUN",  0U },
	{ 780U, 346U,  88U,  72U, "OK",   0U },
	{ 780U, 424U,  88U,  72U, "WPN",  0U },
	{ 876U, 268U, 132U,  96U, "JUMP", 0U },
	{ 876U, 372U, 132U, 124U, "FIRE", 1U }
};

viddef_t vid;
unsigned short d_8to16table[256];
unsigned d_8to24table[256];

static byte s_vid_buffer[QVID_SRC_W * QVID_SRC_H];
static short s_zbuffer[QVID_SRC_W * QVID_SRC_H];
static byte s_surfcache[512 * 1024];

static unsigned long s_pal32[256];
static unsigned long s_prev_pal32[256];
static unsigned char s_prev_indexed[QVID_SRC_W * QVID_SRC_H];
static unsigned char s_prev_valid = 0U;
static unsigned char s_prev_vnc_connected = 0U;
static unsigned long s_frames_since_full = 0UL;
static unsigned long s_last_overlay_rev = 0UL;
static unsigned char s_last_pad_vis = 255U;
static unsigned char s_direct_active = 0U;
static sVCBitmap s_bmp;

#if defined(__arm__)
static unsigned long s_row_buf[960] __attribute__((aligned(64)));

typedef unsigned long (*q_gc_u32_fn)(void *pGC, unsigned long arg1);
typedef unsigned long (*q_disp_info_fn)(void *pDrv, unsigned long *pInfo);

typedef struct
{
	unsigned long pObj;
	unsigned long *pHwFB;
	unsigned long *pVncFB;
	unsigned long *vnc_drv;
	unsigned long *vnc_node;
	unsigned char vnc_connected;
} q_arm_targets_t;

static void q_burst_copy64(void *dst, const void *src, unsigned long n_bytes)
{
	if ((n_bytes >= 64UL) && ((n_bytes & 63UL) == 0UL) &&
		((((unsigned long)dst) & 3UL) == 0UL) && ((((unsigned long)src) & 3UL) == 0UL))
	{
		unsigned char *d = (unsigned char *)dst;
		const unsigned char *s = (const unsigned char *)src;
		unsigned long n = n_bytes;
		__asm__ volatile (
			"1:\n\t"
			"pld    [%[s], #64]\n\t"
			"vldmia %[s]!, {d0-d7}\n\t"
			"vstmia %[d]!, {d0-d7}\n\t"
			"subs   %[n], %[n], #64\n\t"
			"bgt    1b\n\t"
			: [d] "+r" (d), [s] "+r" (s), [n] "+r" (n)
			:
			: "cc", "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7"
		);
		return;
	}
	memcpy(dst, src, n_bytes);
}

static int q_valid_code(unsigned long addr)
{
	return ((addr >= 0x10000UL) && ((addr & 3UL) == 0UL)) ? 1 : 0;
}

static int q_resolve_arm_targets(unsigned long vc_handle, q_arm_targets_t *out)
{
	const unsigned char *va;
	const unsigned char *vh;
	unsigned long *pGC;
	unsigned long pObj;
	unsigned long *node;
	unsigned int count = 0U;

	memset(out, 0, sizeof(*out));
	if ((vc_handle < 0x10000UL) || ((vc_handle & 3UL) != 0UL)) return 0;
	va = (const unsigned char *)vc_handle;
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
	if ((*(const unsigned long *)(pObj + 0x228) != (QVID_LCD_W - 1UL)) ||
		(*(const unsigned long *)(pObj + 0x22c) != (QVID_LCD_H - 1UL))) return 0;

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
			if ((drv[0] == ((unsigned long)drv - 0x14UL)) && (q_valid_code(drv[2]) != 0))
			{
				unsigned long info[20];
				unsigned long rc;
				memset(info, 0, sizeof(info));
				rc = ((q_disp_info_fn)drv[2])(drv, info);
				if ((rc == 0UL) &&
					(info[0] == (QVID_LCD_W - 1UL)) &&
					(info[1] == (QVID_LCD_H - 1UL)) &&
					(info[2] == QVID_LCD_PITCH) &&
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
				(q_valid_code(drv[4]) != 0))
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
#endif

static unsigned char q_btn_visible(unsigned int idx, unsigned char pad_vis)
{
	if (pad_vis != 0U) return 1U;
	return (idx < 3U) ? 1U : 0U;
}

static void q_dim_touch_row(unsigned long *row_buf, unsigned long src_y,
	unsigned char pad_vis, unsigned long span_x0, unsigned long span_x1)
{
	unsigned long ly0 = src_y * 3UL;
	unsigned long ly1 = ly0 + 2UL;
	unsigned int i;

	if ((ly1 < 9UL) || ((ly0 > 47UL) && (ly1 < 268UL)) || (ly0 > 495UL)) return;
	for (i = 0U; i < 16U; i++)
	{
		const q_tbtn_t *b = &s_qbtns[i];
		unsigned long bx0, bx1, k, k_end;
		if (q_btn_visible(i, pad_vis) == 0U) continue;
		if ((ly1 < (unsigned long)b->y) || (ly0 >= (unsigned long)(b->y + b->h))) continue;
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

static void q_draw_overlays(unsigned long *fb, unsigned long vis_mask, unsigned char pad_vis)
{
	const unsigned long sidebar_bg = 0xFF10151CUL;
	const unsigned long orange = 0xFFFF7900UL;
	const unsigned long fire_idle = 0xFFFF5A1FUL;
	const unsigned long slate_border = 0xFF8EA4B8UL;
	const unsigned long hub_border = 0xFF4A5A6AUL;
	const unsigned long white = 0xFFFFFFFFUL;
	const unsigned long idle_text = 0xFFE8F0F8UL;
	const unsigned long fire_text = 0xFFFF9A40UL;
	unsigned int i;

	if (fb == 0) return;
	for (i = 0U; i < 16U; i++)
	{
		const q_tbtn_t *b = &s_qbtns[i];
		unsigned long bx = b->x, by = b->y, bw = b->w, bh = b->h;
		unsigned char active = ((vis_mask & (1UL << i)) != 0UL) ? 1U : 0U;
		unsigned long bcol, bw_px, fcol, y, x;
		if (q_btn_visible(i, pad_vis) == 0U) continue;

		if (active != 0U) { bcol = orange; bw_px = 3UL; fcol = white; }
		else if (b->style == 1U) { bcol = fire_idle; bw_px = 2UL; fcol = fire_text; }
		else if (b->style == 2U) { bcol = orange; bw_px = 2UL; fcol = idle_text; }
		else { bcol = slate_border; bw_px = 2UL; fcol = idle_text; }

		if (bx < 32UL)
		{
			unsigned long x_end = ((bx + bw) < 32UL) ? (bx + bw) : 32UL;
			for (y = by; y < (by + bh); y++)
				for (x = bx; x < x_end; x++) fb[(y * QVID_LCD_W) + x] = sidebar_bg;
		}
		if ((bx + bw) > 992UL)
		{
			unsigned long x_start = (bx > 992UL) ? bx : 992UL;
			for (y = by; y < (by + bh); y++)
				for (x = x_start; x < (bx + bw); x++) fb[(y * QVID_LCD_W) + x] = sidebar_bg;
		}

		for (y = 0UL; y < bh; y++)
		{
			unsigned long *row = fb + ((by + y) * QVID_LCD_W) + bx;
			if ((y < bw_px) || (y >= (bh - bw_px)))
			{
				for (x = 0UL; x < bw; x++) row[x] = bcol;
			}
			else if ((active != 0U) &&
				(((y >= bw_px) && (y < (bw_px + 3UL))) ||
				 ((y >= (bh - bw_px - 3UL)) && (y < (bh - bw_px)))))
			{
				for (x = 0UL; x < bw; x++) row[x] = orange;
			}
			else
			{
				for (x = 0UL; x < bw_px; x++) { row[x] = bcol; row[bw - 1UL - x] = bcol; }
			}
		}
		PpcUiFont_DrawTextCentered(fb, QVID_LCD_W, QVID_LCD_H,
			(signed long)bx, (signed long)by, (signed long)bw, (signed long)bh,
			b->label, 2UL, fcol);
	}

	if (pad_vis != 0U)
	{
		unsigned long hx = 92UL, hy = 344UL, hw = 72UL, hh = 72UL, x, y;
		for (x = 0UL; x < hw; x++)
		{
			fb[(hy * QVID_LCD_W) + hx + x] = hub_border;
			fb[((hy + hh - 1UL) * QVID_LCD_W) + hx + x] = hub_border;
		}
		for (y = 1UL; y < (hh - 1UL); y++)
		{
			fb[((hy + y) * QVID_LCD_W) + hx] = hub_border;
			fb[((hy + y) * QVID_LCD_W) + hx + hw - 1UL] = hub_border;
		}
	}
}

static void q_draw_badge(unsigned long *fb)
{
	const unsigned long ps = 3UL;
	const unsigned long gh = 7UL * ps;
	const unsigned long pitch = 6UL * ps;
	const unsigned long text_w = (9UL * pitch) - ps;
	const unsigned long pad_x = 4UL * ps;
	const unsigned long pad_y = 3UL * ps;
	const unsigned long accent_w = 2UL * ps;
	const unsigned long border = ps - 1UL;
	const unsigned long bw = accent_w + pad_x + text_w + pad_x;
	const unsigned long bh = pad_y + gh + pad_y;
	const unsigned long bx = QVID_LCD_W - bw - (4UL * ps);
	const unsigned long by = 3UL * ps;
	const unsigned long bg = 0xFF12161CUL;
	const unsigned long orange = 0xFFFF7900UL;
	const unsigned long white = 0xFFFFFFFFUL;
	unsigned long y, x;

	if (fb == 0) return;
	for (y = 0UL; y < bh; y++)
	{
		unsigned long *row = fb + ((by + y) * QVID_LCD_W) + bx;
		unsigned char hb = ((y < border) || (y >= (bh - border))) ? 1U : 0U;
		for (x = 0UL; x < bw; x++)
		{
			row[x] = ((hb != 0U) || (x < accent_w) || (x >= (bw - border))) ? orange : bg;
		}
	}
	PpcUiFont_DrawText(fb, QVID_LCD_W, QVID_LCD_H,
		(signed long)(bx + accent_w + pad_x), (signed long)(by + pad_y), "B&R", ps, orange);
	PpcUiFont_DrawText(fb, QVID_LCD_W, QVID_LCD_H,
		(signed long)(bx + accent_w + pad_x + (4UL * pitch)), (signed long)(by + pad_y), "PPC30", ps, white);
}

static void q_fill_rect(unsigned long *fb, signed long x, signed long y, signed long w, signed long h, unsigned long col)
{
	signed long xx, yy;
	if (fb == 0) return;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if ((x + w) > (signed long)QVID_LCD_W) w = (signed long)QVID_LCD_W - x;
	if ((y + h) > (signed long)QVID_LCD_H) h = (signed long)QVID_LCD_H - y;
	for (yy = y; yy < (y + h); yy++)
	{
		unsigned long *row = fb + ((unsigned long)yy * QVID_LCD_W) + (unsigned long)x;
		for (xx = 0; xx < w; xx++) row[xx] = col;
	}
}

static void q_draw_rect_border(unsigned long *fb, signed long x, signed long y, signed long w, signed long h, unsigned long col)
{
	q_fill_rect(fb, x, y, w, 2, col);
	q_fill_rect(fb, x, y + h - 2, w, 2, col);
	q_fill_rect(fb, x, y, 2, h, col);
	q_fill_rect(fb, x + w - 2, y, 2, h, col);
}

void QuakeVid_RequestFullRefresh(void)
{
	s_prev_valid = 0U;
	s_last_pad_vis = 255U;
	s_last_overlay_rev = 0UL;
}

void QuakeVid_ResetOverlay(void)
{
	s_prev_valid = 0U;
}

unsigned char QuakeVid_IsDirectFbActive(void)
{
	return s_direct_active;
}

void QuakeVid_CheckBackButton(void)
{
	if ((gPpcUi.TouchActive != 0) &&
		(gPpcUi.TouchX >= 392U) && (gPpcUi.TouchX < 632U) &&
		(gPpcUi.TouchY >= 354U) && (gPpcUi.TouchY < 394U))
	{
		gPpcUi.RequestScreen = 0U;
	}
	else if ((gPpcUi.TouchActive != 0) &&
		(gPpcUi.TouchX >= 192U) && (gPpcUi.TouchX < 264U) &&
		(gPpcUi.TouchY >= 9U) && (gPpcUi.TouchY < 48U))
	{
		gPpcUi.RequestScreen = 0U;
	}
}

void QuakeVid_DrawStatusCard(const char *title, const char *line1, const char *line2,
	const char *line3, unsigned char show_back_btn, unsigned char is_error)
{
	unsigned long *fb = (unsigned long *)gPpcUi.BackBufferAddr;
	unsigned long vc = (unsigned long)gPpcUi.VcHandle;
	unsigned long accent = is_error ? 0xFFE84855UL : 0xFFFF7900UL;
	unsigned long i;

	if ((fb == 0) || (vc == 0UL)) return;
	for (i = 0UL; i < (QVID_LCD_W * QVID_LCD_H); i++) fb[i] = 0xFF0A0E14UL;

	q_fill_rect(fb, 220, 170, 584, 240, 0xFF141B24UL);
	q_draw_rect_border(fb, 220, 170, 584, 240, accent);
	q_fill_rect(fb, 220, 170, 584, 34, 0xFF1D2733UL);
	PpcUiFont_DrawText(fb, QVID_LCD_W, QVID_LCD_H, 238, 180, title, 2UL, accent);
	if (line1 != 0) PpcUiFont_DrawTextCentered(fb, QVID_LCD_W, QVID_LCD_H, 236, 226, 552, 28, line1, 2UL, 0xFF00E5FFUL);
	if (line2 != 0) PpcUiFont_DrawTextCentered(fb, QVID_LCD_W, QVID_LCD_H, 236, 266, 552, 28, line2, 2UL, 0xFF94A3B8UL);
	if (line3 != 0) PpcUiFont_DrawTextCentered(fb, QVID_LCD_W, QVID_LCD_H, 236, 306, 552, 28, line3, 2UL, 0xFFFF9A40UL);
	if (show_back_btn != 0U)
	{
		q_fill_rect(fb, 392, 354, 240, 40, 0xFF1E293BULL);
		q_draw_rect_border(fb, 392, 354, 240, 40, 0xFFFF7900UL);
		PpcUiFont_DrawTextCentered(fb, QVID_LCD_W, QVID_LCD_H, 392, 354, 240, 40, "BACK TO MONITOR", 2UL, 0xFFFFFFFFUL);
	}
	q_draw_badge(fb);

	if (VA_Saccess(1, (VCHANDLE)vc) == 0U)
	{
		unsigned char done = 0U;
#if defined(__arm__)
		if (QuakeSys_IsArsim() == 0U)
		{
			q_arm_targets_t tgt;
			if (q_resolve_arm_targets(vc, &tgt) != 0)
			{
				unsigned long y;
				for (y = 0UL; y < QVID_LCD_H; y++)
				{
					q_burst_copy64(tgt.pHwFB + (y * QVID_LCD_W), fb + (y * QVID_LCD_W), QVID_LCD_PITCH);
					if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0))
					{
						q_burst_copy64(tgt.pVncFB + (y * QVID_LCD_W), fb + (y * QVID_LCD_W), QVID_LCD_PITCH);
					}
				}
				if ((tgt.vnc_connected != 0U) && (tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
				{
					signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
					signed long saved[4];
					saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
					dirty[0] = 0; dirty[1] = 0; dirty[2] = QVID_LCD_W - 1; dirty[3] = QVID_LCD_H - 1;
					(void)((q_gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
					dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
				}
				s_direct_active = 1U;
				done = 1U;
			}
		}
#endif
		if (done == 0U)
		{
			s_bmp.vpInternalData = 0UL;
			s_bmp.vpData = (unsigned long)fb;
			s_bmp.iBPP = 32;
			s_bmp.iWidth = (signed long)QVID_LCD_W;
			s_bmp.iHeight = (signed long)QVID_LCD_H;
			s_bmp.ulFlags = 0UL;
			(void)VA_BlitBitmap(1, (VCHANDLE)vc, (unsigned long)&s_bmp, 0, 0, 0, 0, 0, 0, 0UL);
		}
		(void)VA_Srelease(1, (VCHANDLE)vc);
	}
}

void VID_SetPalette(unsigned char *palette)
{
	int i;
	if (palette == 0) return;
	for (i = 0; i < 256; i++)
	{
		unsigned long r = palette[(i * 3) + 0];
		unsigned long g = palette[(i * 3) + 1];
		unsigned long b = palette[(i * 3) + 2];
		unsigned long c32 = 0xFF000000UL | (r << 16) | (g << 8) | b;
		s_pal32[i] = c32;
		d_8to24table[i] = (unsigned int)c32;
		d_8to16table[i] = (unsigned short)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
	}
}

void VID_ShiftPalette(unsigned char *palette)
{
	VID_SetPalette(palette);
}

void VID_Init(unsigned char *palette)
{
	vid.maxwarpwidth = vid.width = vid.conwidth = QVID_SRC_W;
	vid.maxwarpheight = vid.height = vid.conheight = QVID_SRC_H;
	vid.aspect = 1.0f;
	vid.numpages = 1;
	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong(*((int *)vid.colormap + 2048));
	vid.buffer = vid.conbuffer = s_vid_buffer;
	vid.rowbytes = vid.conrowbytes = QVID_SRC_W;

	d_pzbuffer = s_zbuffer;
	D_InitCaches(s_surfcache, sizeof(s_surfcache));
	VID_SetPalette(palette);
	s_prev_valid = 0U;
}

void VID_Shutdown(void)
{
	s_direct_active = 0U;
}

void VID_Update(vrect_t *rects)
{
	unsigned long vc = (unsigned long)gPpcUi.VcHandle;
	unsigned long *wb = (unsigned long *)gPpcUi.BackBufferAddr;
	unsigned long cur_rev = QuakeIn_GetOverlayRev();
	unsigned char pad_vis = QuakeIn_IsPadVisible();
	unsigned long vis_mask = QuakeIn_GetTouchVisualMask();
	unsigned char ovr_changed = ((cur_rev != s_last_overlay_rev) || (pad_vis != s_last_pad_vis)) ? 1U : 0U;
	unsigned char presented_hw = 0U;
	(void)rects;

	if ((gPpcUi.ActiveScreen != 8U) || (vc == 0UL) || (wb == 0)) return;
	if (VA_Saccess(1, (VCHANDLE)vc) != 0U) return;

#if defined(__arm__)
	if (QuakeSys_IsArsim() == 0U)
	{
		q_arm_targets_t tgt;
		if (q_resolve_arm_targets(vc, &tgt) != 0)
		{
			unsigned char vnc_just = ((tgt.vnc_connected != 0U) && (s_prev_vnc_connected == 0U)) ? 1U : 0U;
			unsigned char is_full = ((s_prev_valid == 0U) || (vnc_just != 0U) ||
				(pad_vis != s_last_pad_vis) ||
				(memcmp(s_prev_pal32, s_pal32, sizeof(s_prev_pal32)) != 0) ||
				(s_frames_since_full >= 150UL)) ? 1U : 0U;
			unsigned char any_changed = 0U;
			unsigned long y_last = 0UL;
			unsigned long y;

			s_prev_vnc_connected = tgt.vnc_connected;
			if (is_full != 0U)
			{
				for (y = 0UL; y < QVID_LCD_H; y++)
				{
					unsigned long *hrow = tgt.pHwFB + (y * QVID_LCD_W);
					memset(hrow, 0, 32UL * 4UL);
					memset(hrow + 992UL, 0, 32UL * 4UL);
					if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0))
					{
						unsigned long *vrow = tgt.pVncFB + (y * QVID_LCD_W);
						memset(vrow, 0, 32UL * 4UL);
						memset(vrow + 992UL, 0, 32UL * 4UL);
					}
					if (gPpcUi.WebActive != 0)
					{
						unsigned long *wrow = wb + (y * QVID_LCD_W);
						memset(wrow, 0, 32UL * 4UL);
						memset(wrow + 992UL, 0, 32UL * 4UL);
					}
				}
			}

			for (y = 0UL; y < QVID_SRC_H; y++)
			{
				const unsigned char *srow = s_vid_buffer + (y * QVID_SRC_W);
				unsigned char *prow = s_prev_indexed + (y * QVID_SRC_W);
				unsigned long b = 0UL;
				unsigned long dy_base;
				unsigned long *h0;
				unsigned long *v0 = 0;

				if ((is_full == 0U) && (memcmp(srow, prow, QVID_SRC_W) == 0)) continue;
				any_changed = 1U;
				y_last = y;
				dy_base = (y * 3UL) * QVID_LCD_W;
				h0 = tgt.pHwFB + dy_base;
				if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0)) v0 = tgt.pVncFB + dy_base;

				while (b < 20UL)
				{
					unsigned long b_start, b_end, sx_start, sx_end, sx, span_off, span_bytes;
					unsigned long *dp;
					const unsigned long *sp;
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
					if (is_full != 0U) { b_end = 19UL; b = 20UL; }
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
					sp = dp;
					for (sx = sx_start; sx < sx_end; sx += 4UL)
					{
						unsigned long p0 = s_pal32[srow[sx]];
						unsigned long p1 = s_pal32[srow[sx + 1UL]];
						unsigned long p2 = s_pal32[srow[sx + 2UL]];
						unsigned long p3 = s_pal32[srow[sx + 3UL]];
						dp[0] = p0; dp[1] = p0; dp[2] = p0;
						dp[3] = p1; dp[4] = p1; dp[5] = p1;
						dp[6] = p2; dp[7] = p2; dp[8] = p2;
						dp[9] = p3; dp[10] = p3; dp[11] = p3;
						dp += 12;
					}
					span_off = 32UL + (b_start * 48UL);
					span_bytes = (b_end - b_start + 1UL) * 192UL;
					q_dim_touch_row(s_row_buf, y, pad_vis, span_off, span_off + ((b_end - b_start + 1UL) * 48UL));
					q_burst_copy64(h0 + span_off, sp, span_bytes);
					q_burst_copy64(h0 + QVID_LCD_W + span_off, sp, span_bytes);
					q_burst_copy64(h0 + (QVID_LCD_W * 2UL) + span_off, sp, span_bytes);
					if (v0 != 0)
					{
						q_burst_copy64(v0 + span_off, sp, span_bytes);
						q_burst_copy64(v0 + QVID_LCD_W + span_off, sp, span_bytes);
						q_burst_copy64(v0 + (QVID_LCD_W * 2UL) + span_off, sp, span_bytes);
					}
					if (gPpcUi.WebActive != 0)
					{
						unsigned long *w0 = wb + dy_base;
						q_burst_copy64(w0 + span_off, sp, span_bytes);
						q_burst_copy64(w0 + QVID_LCD_W + span_off, sp, span_bytes);
						q_burst_copy64(w0 + (QVID_LCD_W * 2UL) + span_off, sp, span_bytes);
					}
				}
				memcpy(prow, srow, QVID_SRC_W);
			}

			if ((any_changed != 0U) || (ovr_changed != 0U))
			{
				q_draw_overlays(tgt.pHwFB, vis_mask, pad_vis);
				if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0)) q_draw_overlays(tgt.pVncFB, vis_mask, pad_vis);
				if (gPpcUi.WebActive != 0) q_draw_overlays(wb, vis_mask, pad_vis);
			}
			q_draw_badge(tgt.pHwFB);
			if ((tgt.vnc_connected != 0U) && (tgt.pVncFB != 0)) q_draw_badge(tgt.pVncFB);
			if (gPpcUi.WebActive != 0) q_draw_badge(wb);

			if ((tgt.vnc_connected != 0U) && ((any_changed != 0U) || (ovr_changed != 0U)) && (tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
			{
				signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
				signed long saved[4];
				saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
				dirty[0] = 0; dirty[1] = 0;
				dirty[2] = (signed long)(QVID_LCD_W - 1UL);
				dirty[3] = ((is_full != 0U) || (ovr_changed != 0U)) ? (signed long)(QVID_LCD_H - 1UL) : (signed long)((y_last * 3UL) + 2UL);
				(void)((q_gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
				dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
			}

			if (any_changed != 0U)
			{
				memcpy(s_prev_pal32, s_pal32, sizeof(s_prev_pal32));
				s_prev_valid = 1U;
				s_frames_since_full = (is_full != 0U) ? 0UL : (s_frames_since_full + 1UL);
			}
			s_last_overlay_rev = cur_rev;
			s_last_pad_vis = pad_vis;
			s_direct_active = 1U;
			presented_hw = 1U;
		}
	}
#endif

	if (presented_hw == 0U)
	{
		unsigned long y, x;
		for (y = 0UL; y < QVID_LCD_H; y++)
		{
			unsigned long *r = wb + (y * QVID_LCD_W);
			memset(r, 0, 32UL * 4UL);
			memset(r + 992UL, 0, 32UL * 4UL);
		}
		for (y = 0UL; y < QVID_SRC_H; y++)
		{
			const unsigned char *srow = s_vid_buffer + (y * QVID_SRC_W);
			unsigned long *d0 = wb + ((y * 3UL) * QVID_LCD_W) + 32UL;
			unsigned long *d1 = d0 + QVID_LCD_W;
			unsigned long *d2 = d1 + QVID_LCD_W;
			for (x = 0UL; x < QVID_SRC_W; x++)
			{
				unsigned long p = s_pal32[srow[x]];
				d0[0] = p; d0[1] = p; d0[2] = p;
				d0 += 3;
			}
			q_dim_touch_row(wb + ((y * 3UL) * QVID_LCD_W) + 32UL, y, pad_vis, 32UL, 992UL);
			memcpy(d1, wb + ((y * 3UL) * QVID_LCD_W) + 32UL, 960UL * 4UL);
			memcpy(d2, wb + ((y * 3UL) * QVID_LCD_W) + 32UL, 960UL * 4UL);
		}
		q_draw_overlays(wb, vis_mask, pad_vis);
		q_draw_badge(wb);
		s_bmp.vpInternalData = 0UL;
		s_bmp.vpData = (unsigned long)wb;
		s_bmp.iBPP = 32;
		s_bmp.iWidth = (signed long)QVID_LCD_W;
		s_bmp.iHeight = (signed long)QVID_LCD_H;
		s_bmp.ulFlags = 0UL;
		(void)VA_BlitBitmap(1, (VCHANDLE)vc, (unsigned long)&s_bmp, 0, 0, 0, 0, 0, 0, 0UL);
		s_last_overlay_rev = cur_rev;
		s_last_pad_vis = pad_vis;
		s_direct_active = 0U;
	}

	(void)VA_Srelease(1, (VCHANDLE)vc);
}

void D_BeginDirectRect(int x, int y, byte *pbitmap, int width, int height)
{
	(void)x; (void)y; (void)pbitmap; (void)width; (void)height;
}

void D_EndDirectRect(int x, int y, int width, int height)
{
	(void)x; (void)y; (void)width; (void)height;
}
