#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsIODiag.h>
#include <astime.h>
#include <visapi.h>

#include "PpcHalDisplay.h"

/*
 * Direct-framebuffer display HAL for B&R 4PPC30.101G-23B (TI AM335x, AR 6.6.3, VC 6.5.0).
 * Pixel format: 32-bpp BGRA (LE bytes [B, G, R, X] = 0xFFRRGGBB), stride 4096 bytes.
 *
 * ARM hardware path:
 *   Unwraps visapi.br wrapper -> visvc.br vc_handle -> IGraphicContext -> CDisp335x
 *   DMA framebuffer (pHwFB) with VFPv3 64-byte burst writes (write-only; never read pHwFB).
 *   Updates pVncFB on demand when a VNC client is connected.
 *
 * Fallback path (ARsim or incompatible driver signature):
 *   IGraphicContext::DrawBlitColorToColor -> VISAPI VA_BlitBitmap.
 */

enum
{
	PPC_MAX_DIRTY_RECTS = 16U,
	PPC_TOTAL_PIXELS = (PPC_LCD_W * PPC_LCD_H)
};

typedef struct
{
	unsigned long x0;
	unsigned long y0;
	unsigned long x1;
	unsigned long y1;
} ppc_dirty_rect_t;

static unsigned long s_back_fb[PPC_LCD_W * PPC_LCD_H] __attribute__((aligned(64)));
static sVCBitmap s_bmp;
static VCHANDLE s_vc_handle = 0UL;
static unsigned long s_hw_fb_addr = 0UL;
static unsigned char s_is_arsim = 1U;
static unsigned char s_direct_active = 0U;
static unsigned char s_prev_vnc_connected = 0U;
static unsigned char s_vnc_just_connected = 0U;
static unsigned long s_last_blit_us = 0UL;
static ppc_dirty_rect_t s_dirty_rects[PPC_MAX_DIRTY_RECTS];
static unsigned int s_dirty_count = 0U;
static unsigned char s_dirty_full = 1U;
static unsigned short s_last_dirty_pct = 100U;
static unsigned long s_last_dirty_chunks = 0UL;

static unsigned long get_ticks_us(void)
{
	return ((unsigned long)clock_ms()) * 1000UL;
}

void PpcHalDisp_FastBurstCopy64(void *dst, const void *src, unsigned long n_bytes)
{
#if defined(__arm__)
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
#endif
	memcpy(dst, src, n_bytes);
}

static int ensure_vc_handle(void)
{
	if (s_vc_handle != 0UL)
	{
		return 1;
	}
	s_vc_handle = VA_Setup(1, (plcstring *)"Visu");
	if (s_vc_handle == 0UL)
	{
		return 0;
	}
	s_bmp.vpInternalData = 0UL;
	s_bmp.vpData = (unsigned long)&s_back_fb[0];
	s_bmp.iBPP = 32;
	s_bmp.iWidth = (signed long)PPC_LCD_W;
	s_bmp.iHeight = (signed long)PPC_LCD_H;
	s_bmp.ulFlags = 0UL;
	return 1;
}

#if defined(__arm__)
typedef unsigned long (*hal_gc_void_fn)(void *pGC);
typedef unsigned long (*hal_gc_u32_fn)(void *pGC, unsigned long arg1);
typedef unsigned long (*hal_gc_draw_blit_fn)(
	void *pGC, const void *pSrcData,
	signed long destX, signed long destY,
	signed long destW, signed long destH,
	signed long srcW, signed long srcH,
	unsigned long srcBpp);
typedef unsigned long (*hal_disp_info_fn)(void *pDrv, unsigned long *pInfo);

typedef struct
{
	unsigned long pObj;
	unsigned long *pGC;
	unsigned long *pHwFB;
	unsigned long *pVncFB;
	unsigned long *vnc_drv;
	unsigned long *vnc_node;
	unsigned char vnc_connected;
} hal_arm_targets_t;

static int is_valid_code_ptr(unsigned long addr)
{
	return ((addr >= 0x10000UL) && ((addr & 3UL) == 0UL)) ? 1 : 0;
}

static int resolve_arm_targets(hal_arm_targets_t *out)
{
	const unsigned char *va;
	const unsigned char *vh;
	unsigned long *pGC;
	unsigned long pObj;
	unsigned long *node;
	unsigned int count = 0U;

	memset(out, 0, sizeof(*out));
	if ((s_vc_handle < 0x10000UL) || ((s_vc_handle & 3UL) != 0UL))
	{
		return 0;
	}
	va = (const unsigned char *)s_vc_handle;
	if (*(const unsigned long *)(va + 0x000) != 0xDEADAFFEUL)
	{
		return 0;
	}
	vh = *(const unsigned char *const *)(va + 0x108);
	if ((vh == 0) || ((unsigned long)vh < 0x10000UL) || (((unsigned long)vh & 3UL) != 0UL))
	{
		return 0;
	}
	if ((*(const unsigned long *)(vh + 0x000) != 0xDEADAFFEUL) ||
		(*(const unsigned long *)(vh + 0x10c) != 0x88CCFFAAUL))
	{
		return 0;
	}
	if ((vh[0x103] != 0U) || (vh[0x104] == 0U))
	{
		return 0;
	}
	pGC = *(unsigned long *const *)(vh + 0x138);
	if ((pGC == 0) || ((unsigned long)pGC < 0x10000UL) || (((unsigned long)pGC & 3UL) != 0UL))
	{
		return 0;
	}
	pObj = pGC[0];
	if ((pObj < 0x10000UL) || (pObj != ((unsigned long)pGC - 0x14UL)))
	{
		return 0;
	}
	if ((*(const unsigned long *)(pObj + 0x228) != (PPC_LCD_W - 1UL)) ||
		(*(const unsigned long *)(pObj + 0x22c) != (PPC_LCD_H - 1UL)))
	{
		return 0;
	}

	out->pObj = pObj;
	out->pGC = pGC;

	node = *(unsigned long *const *)(pObj + 0x23c);
	while ((node != 0) && (count < 8U))
	{
		unsigned long *drv;
		if (((unsigned long)node < 0x10000UL) || (((unsigned long)node & 3UL) != 0UL))
		{
			break;
		}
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
				rc = ((hal_disp_info_fn)drv[2])(drv, info);
				if ((rc == 0UL) &&
					(info[0] == (PPC_LCD_W - 1UL)) &&
					(info[1] == (PPC_LCD_H - 1UL)) &&
					(info[2] == PPC_LCD_PITCH_BYTES) &&
					(info[4] == 32UL) &&
					(info[12] == 0xC8D9UL) &&
					(info[5] >= 0x10000UL) && ((info[5] & 3UL) == 0UL) &&
					(info[6] == node[1]))
				{
					out->pHwFB = (unsigned long *)info[5];
					s_hw_fb_addr = (unsigned long)out->pHwFB;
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

static unsigned short try_gc_blit(unsigned long *pGC, const unsigned long *src,
	unsigned long y0, unsigned long h)
{
	hal_gc_void_fn fn_reset;
	hal_gc_void_fn fn_clip_clear;
	hal_gc_void_fn fn_flag_clear_all;
	hal_gc_draw_blit_fn fn_draw_blit;
	hal_gc_u32_fn fn_paint_begin;
	hal_gc_void_fn fn_paint_end;
	unsigned long rc;

	if ((pGC == 0) ||
		(is_valid_code_ptr(pGC[0x45]) == 0) ||
		(is_valid_code_ptr(pGC[0x08]) == 0) ||
		(is_valid_code_ptr(pGC[0x0e]) == 0) ||
		(is_valid_code_ptr(pGC[0x15]) == 0) ||
		(is_valid_code_ptr(pGC[0x18]) == 0) ||
		(is_valid_code_ptr(pGC[0x19]) == 0))
	{
		return 1U;
	}
	fn_reset = (hal_gc_void_fn)pGC[0x45];
	fn_clip_clear = (hal_gc_void_fn)pGC[0x08];
	fn_flag_clear_all = (hal_gc_void_fn)pGC[0x0e];
	fn_draw_blit = (hal_gc_draw_blit_fn)pGC[0x15];
	fn_paint_begin = (hal_gc_u32_fn)pGC[0x18];
	fn_paint_end = (hal_gc_void_fn)pGC[0x19];

	(void)fn_reset(pGC);
	(void)fn_clip_clear(pGC);
	(void)fn_flag_clear_all(pGC);
	(void)fn_paint_begin(pGC, 1UL);
	rc = fn_draw_blit(pGC, src, 0, (signed long)y0,
		(signed long)PPC_LCD_W, (signed long)h,
		(signed long)PPC_LCD_W, (signed long)h, 32UL);
	(void)fn_paint_end(pGC);
	return (rc == 0UL) ? 0U : 1U;
}
#endif

void PpcHalDisp_Init(void)
{
	memset(s_back_fb, 0, sizeof(s_back_fb));
	s_vc_handle = 0UL;
	s_hw_fb_addr = 0UL;
	s_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	s_direct_active = 0U;
	s_prev_vnc_connected = 0U;
	s_vnc_just_connected = 0U;
	s_last_blit_us = 0UL;
	s_dirty_count = 0U;
	s_dirty_full = 1U;
	s_last_dirty_pct = 100U;
	s_last_dirty_chunks = 0UL;
}

void PpcHalDisp_Exit(void)
{
	s_vc_handle = 0UL;
	s_direct_active = 0U;
	s_prev_vnc_connected = 0U;
	s_vnc_just_connected = 0U;
	s_dirty_count = 0U;
	s_dirty_full = 1U;
	s_last_dirty_pct = 100U;
	s_last_dirty_chunks = 0UL;
}

void PpcHalDisp_BeginFrame(void)
{
	s_dirty_count = 0U;
}

void PpcHalDisp_AddDirtyRect(signed long x, signed long y, signed long w, signed long h)
{
	signed long x0 = x;
	signed long y0 = y;
	signed long x1 = x + w - 1;
	signed long y1 = y + h - 1;
	unsigned long ax0;
	unsigned long ax1;

	if ((s_dirty_full != 0U) || (w <= 0) || (h <= 0))
	{
		return;
	}
	if ((x1 < 0) || (y1 < 0) || (x0 >= (signed long)PPC_LCD_W) || (y0 >= (signed long)PPC_LCD_H))
	{
		return;
	}
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 >= (signed long)PPC_LCD_W) x1 = (signed long)PPC_LCD_W - 1;
	if (y1 >= (signed long)PPC_LCD_H) y1 = (signed long)PPC_LCD_H - 1;

	/* Align horizontal bounds to 16 px (64 B) for VFPv3 burst transfers */
	ax0 = ((unsigned long)x0) & ~15UL;
	ax1 = (((unsigned long)x1) + 16UL) & ~15UL;
	if (ax1 > PPC_LCD_W) ax1 = PPC_LCD_W;
	if (ax1 <= ax0) return;

	if (s_dirty_count >= (unsigned int)PPC_MAX_DIRTY_RECTS)
	{
		s_dirty_full = 1U;
		return;
	}
	s_dirty_rects[s_dirty_count].x0 = ax0;
	s_dirty_rects[s_dirty_count].y0 = (unsigned long)y0;
	s_dirty_rects[s_dirty_count].x1 = ax1 - 1UL;
	s_dirty_rects[s_dirty_count].y1 = (unsigned long)y1;
	s_dirty_count++;
}

void PpcHalDisp_InvalidateDirty(void)
{
	s_dirty_full = 1U;
}

unsigned short PpcHalDisp_GetLastDirtyPct(void)
{
	return s_last_dirty_pct;
}

unsigned long PpcHalDisp_GetLastDirtyChunks(void)
{
	return s_last_dirty_chunks;
}

unsigned long *PpcHalDisp_GetBackBuffer(void)
{
	return s_back_fb;
}

unsigned long PpcHalDisp_GetVcHandle(void)
{
	(void)ensure_vc_handle();
	return (unsigned long)s_vc_handle;
}

unsigned long PpcHalDisp_GetHwFbAddr(void)
{
	return s_hw_fb_addr;
}

unsigned char PpcHalDisp_IsDirectFbActive(void)
{
	return s_direct_active;
}

unsigned char PpcHalDisp_IsArsim(void)
{
	return s_is_arsim;
}

unsigned long PpcHalDisp_GetLastBlitUs(void)
{
	return s_last_blit_us;
}

unsigned char PpcHalDisp_WasVncJustConnected(void)
{
	return s_vnc_just_connected;
}

unsigned short PpcHalDisp_PresentRect(unsigned long x0, unsigned long y0,
	unsigned long x1, unsigned long y1, unsigned char sync_vnc)
{
	unsigned short st;
	unsigned long t0;
	unsigned long span_bytes;
	unsigned long y;

	if (ensure_vc_handle() == 0)
	{
		return 100U;
	}
	if (x0 >= PPC_LCD_W) x0 = 0UL;
	if (y0 >= PPC_LCD_H) y0 = 0UL;
	if (x1 >= PPC_LCD_W) x1 = PPC_LCD_W - 1UL;
	if (y1 >= PPC_LCD_H) y1 = PPC_LCD_H - 1UL;
	if ((x0 > x1) || (y0 > y1))
	{
		return 0U;
	}

	/* Align horizontal span to 16 pixels (64 bytes) for VFPv3 burst transfers */
	x0 &= ~15UL;
	x1 = (x1 + 16UL) & ~15UL;
	if (x1 > PPC_LCD_W)
	{
		x1 = PPC_LCD_W;
	}
	else if (x1 == 0UL)
	{
		x1 = 16UL;
	}
	span_bytes = (x1 - x0) * 4UL;

	st = VA_Saccess(1, s_vc_handle);
	if (st != 0U)
	{
		/* Never call VA_Srelease if VA_Saccess did not succeed */
		return st;
	}

	t0 = get_ticks_us();

#if defined(__arm__)
	if (s_is_arsim == 0U)
	{
		hal_arm_targets_t tgt;
		if (resolve_arm_targets(&tgt) != 0)
		{
			unsigned char vnc_now = tgt.vnc_connected;
			unsigned char vnc_full = ((vnc_now != 0U) && (s_prev_vnc_connected == 0U)) ? 1U : 0U;
			unsigned long fy0 = (vnc_full != 0U) ? 0UL : y0;
			unsigned long fy1 = (vnc_full != 0U) ? (PPC_LCD_H - 1UL) : y1;
			unsigned long fx0 = (vnc_full != 0U) ? 0UL : x0;
			unsigned long fbytes = (vnc_full != 0U) ? PPC_LCD_PITCH_BYTES : span_bytes;

			s_vnc_just_connected = vnc_full;
			s_prev_vnc_connected = vnc_now;

			if ((fx0 == 0UL) && (fbytes == PPC_LCD_PITCH_BYTES))
			{
				unsigned long off = fy0 * PPC_LCD_W;
				unsigned long total_bytes = (fy1 - fy0 + 1UL) * PPC_LCD_PITCH_BYTES;
				PpcHalDisp_FastBurstCopy64(tgt.pHwFB + off, s_back_fb + off, total_bytes);
				if ((vnc_now != 0U) && (tgt.pVncFB != 0) && ((sync_vnc != 0U) || (vnc_full != 0U)))
				{
					PpcHalDisp_FastBurstCopy64(tgt.pVncFB + off, s_back_fb + off, total_bytes);
				}
			}
			else
			{
				for (y = fy0; y <= fy1; y++)
				{
					unsigned long off = (y * PPC_LCD_W) + fx0;
					PpcHalDisp_FastBurstCopy64(tgt.pHwFB + off, s_back_fb + off, fbytes);
					if ((vnc_now != 0U) && (tgt.pVncFB != 0) && ((sync_vnc != 0U) || (vnc_full != 0U)))
					{
						PpcHalDisp_FastBurstCopy64(tgt.pVncFB + off, s_back_fb + off, fbytes);
					}
				}
			}

			if ((vnc_now != 0U) && ((sync_vnc != 0U) || (vnc_full != 0U)) &&
				(tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
			{
				signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
				signed long saved[4];
				saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
				dirty[0] = (signed long)fx0;
				dirty[1] = (signed long)fy0;
				dirty[2] = (signed long)((vnc_full != 0U) ? (PPC_LCD_W - 1UL) : (x1 - 1UL));
				dirty[3] = (signed long)fy1;
				(void)((hal_gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
				dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
			}

			s_direct_active = 1U;
			if ((fx0 == 0UL) && (fy0 == 0UL) && (fbytes == PPC_LCD_PITCH_BYTES) && (fy1 == (PPC_LCD_H - 1UL)))
			{
				s_dirty_full = 0U;
				s_dirty_count = 0U;
				s_last_dirty_chunks = (unsigned long)(PPC_TOTAL_PIXELS / 16U);
				s_last_dirty_pct = 100U;
			}
			s_last_blit_us = get_ticks_us() - t0;
			(void)VA_Srelease(1, s_vc_handle);
			return 0U;
		}
		else if (tgt.pGC != 0)
		{
			unsigned short gc_st = try_gc_blit(tgt.pGC,
				s_back_fb + (y0 * PPC_LCD_W), y0, y1 - y0 + 1UL);
			if (gc_st == 0U)
			{
				s_direct_active = 1U;
				if ((x0 == 0UL) && (y0 == 0UL) && (x1 == PPC_LCD_W) && (y1 == (PPC_LCD_H - 1UL)))
				{
					s_dirty_full = 0U;
					s_dirty_count = 0U;
					s_last_dirty_chunks = (unsigned long)(PPC_TOTAL_PIXELS / 16U);
					s_last_dirty_pct = 100U;
				}
				s_last_blit_us = get_ticks_us() - t0;
				(void)VA_Srelease(1, s_vc_handle);
				return 0U;
			}
		}
	}
#else
	(void)sync_vnc;
	(void)y;
	(void)span_bytes;
#endif

	s_direct_active = 0U;
	s_bmp.vpData = (unsigned long)&s_back_fb[y0 * PPC_LCD_W];
	s_bmp.iWidth = (signed long)PPC_LCD_W;
	s_bmp.iHeight = (signed long)(y1 - y0 + 1UL);
	st = VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_bmp,
		0, (signed long)y0, 0, 0, 0, 0, 0UL);
	s_bmp.vpData = (unsigned long)&s_back_fb[0];
	if ((st == 0U) && (x0 == 0UL) && (y0 == 0UL) && (x1 == PPC_LCD_W) && (y1 == (PPC_LCD_H - 1UL)))
	{
		s_dirty_full = 0U;
		s_dirty_count = 0U;
		s_last_dirty_chunks = (unsigned long)(PPC_TOTAL_PIXELS / 16U);
		s_last_dirty_pct = 100U;
	}
	s_last_blit_us = get_ticks_us() - t0;
	(void)VA_Srelease(1, s_vc_handle);
	return st;
}

unsigned short PpcHalDisp_PresentDirty(void)
{
	unsigned short st;
	unsigned long t0;
	unsigned int i;
#if defined(__arm__)
	unsigned long y;
#endif

	if (ensure_vc_handle() == 0)
	{
		return 100U;
	}

	st = VA_Saccess(1, s_vc_handle);
	if (st != 0U)
	{
		/* Never call VA_Srelease if VA_Saccess did not succeed */
		return st;
	}

	t0 = get_ticks_us();

#if defined(__arm__)
	if (s_is_arsim == 0U)
	{
		hal_arm_targets_t tgt;
		if (resolve_arm_targets(&tgt) != 0)
		{
			unsigned char vnc_now = tgt.vnc_connected;
			unsigned char vnc_full = ((vnc_now != 0U) && (s_prev_vnc_connected == 0U)) ? 1U : 0U;
			unsigned char force_full = ((s_dirty_full != 0U) || (vnc_full != 0U)) ? 1U : 0U;

			s_vnc_just_connected = vnc_full;
			s_prev_vnc_connected = vnc_now;

			if (force_full != 0U)
			{
				PpcHalDisp_FastBurstCopy64(tgt.pHwFB, s_back_fb, PPC_LCD_FB_BYTES);
				if ((vnc_now != 0U) && (tgt.pVncFB != 0))
				{
					PpcHalDisp_FastBurstCopy64(tgt.pVncFB, s_back_fb, PPC_LCD_FB_BYTES);
				}
				if ((vnc_now != 0U) && (tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
				{
					signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
					signed long saved[4];
					saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
					dirty[0] = 0;
					dirty[1] = 0;
					dirty[2] = (signed long)(PPC_LCD_W - 1UL);
					dirty[3] = (signed long)(PPC_LCD_H - 1UL);
					(void)((hal_gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
					dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
				}
				s_last_dirty_chunks = (unsigned long)(PPC_TOTAL_PIXELS / 16U);
				s_last_dirty_pct = 100U;
			}
			else if (s_dirty_count > 0U)
			{
				unsigned long dirty_pixels = 0UL;
				unsigned long min_x = PPC_LCD_W;
				unsigned long min_y = PPC_LCD_H;
				unsigned long max_x = 0UL;
				unsigned long max_y = 0UL;

				/* Pass 1: flush all explicit dirty rects straight to write-only AM335x DMA FB */
				for (i = 0U; i < s_dirty_count; i++)
				{
					const ppc_dirty_rect_t *r = &s_dirty_rects[i];
					unsigned long span_w = r->x1 - r->x0 + 1UL;
					unsigned long span_bytes = span_w * 4UL;
					unsigned long rows = r->y1 - r->y0 + 1UL;

					for (y = r->y0; y <= r->y1; y++)
					{
						unsigned long off = (y * PPC_LCD_W) + r->x0;
						PpcHalDisp_FastBurstCopy64(tgt.pHwFB + off, s_back_fb + off, span_bytes);
					}
					dirty_pixels += span_w * rows;
					if (r->x0 < min_x) min_x = r->x0;
					if (r->x1 > max_x) max_x = r->x1;
					if (r->y0 < min_y) min_y = r->y0;
					if (r->y1 > max_y) max_y = r->y1;
				}

				/* Pass 2: atomic VNC mirror + single union dirty notification per frame */
				if ((vnc_now != 0U) && (tgt.pVncFB != 0))
				{
					for (i = 0U; i < s_dirty_count; i++)
					{
						const ppc_dirty_rect_t *r = &s_dirty_rects[i];
						unsigned long span_bytes = (r->x1 - r->x0 + 1UL) * 4UL;
						for (y = r->y0; y <= r->y1; y++)
						{
							unsigned long off = (y * PPC_LCD_W) + r->x0;
							PpcHalDisp_FastBurstCopy64(tgt.pVncFB + off, s_back_fb + off, span_bytes);
						}
					}
					if ((tgt.vnc_drv != 0) && (tgt.vnc_node != 0))
					{
						signed long *dirty = (signed long *)((unsigned char *)tgt.pObj + 0x7c8);
						signed long saved[4];
						saved[0] = dirty[0]; saved[1] = dirty[1]; saved[2] = dirty[2]; saved[3] = dirty[3];
						dirty[0] = (signed long)min_x;
						dirty[1] = (signed long)min_y;
						dirty[2] = (signed long)max_x;
						dirty[3] = (signed long)max_y;
						(void)((hal_gc_u32_fn)tgt.vnc_drv[4])(tgt.vnc_drv, tgt.vnc_node[6]);
						dirty[0] = saved[0]; dirty[1] = saved[1]; dirty[2] = saved[2]; dirty[3] = saved[3];
					}
				}

				s_last_dirty_chunks = dirty_pixels >> 4;
				if (dirty_pixels == 0UL)
				{
					s_last_dirty_pct = 0U;
				}
				else
				{
					unsigned long pct = (dirty_pixels * 100UL) / (unsigned long)PPC_TOTAL_PIXELS;
					if (pct == 0UL) pct = 1UL;
					if (pct > 100UL) pct = 100UL;
					s_last_dirty_pct = (unsigned short)pct;
				}
			}
			else
			{
				s_last_dirty_chunks = 0UL;
				s_last_dirty_pct = 0U;
			}

			s_dirty_full = 0U;
			s_dirty_count = 0U;
			s_direct_active = 1U;
			s_last_blit_us = get_ticks_us() - t0;
			(void)VA_Srelease(1, s_vc_handle);
			return 0U;
		}
		else if (tgt.pGC != 0)
		{
			unsigned short gc_st = try_gc_blit(tgt.pGC, s_back_fb, 0UL, PPC_LCD_H);
			if (gc_st == 0U)
			{
				s_dirty_full = 0U;
				s_dirty_count = 0U;
				s_last_dirty_chunks = (unsigned long)(PPC_TOTAL_PIXELS / 16U);
				s_last_dirty_pct = 100U;
				s_direct_active = 1U;
				s_last_blit_us = get_ticks_us() - t0;
				(void)VA_Srelease(1, s_vc_handle);
				return 0U;
			}
		}
	}
#endif

	{
		unsigned long min_y = 0UL;
		unsigned long max_y = PPC_LCD_H - 1UL;

		if (s_dirty_full == 0U)
		{
			if (s_dirty_count == 0U)
			{
				s_direct_active = 0U;
				s_last_dirty_chunks = 0UL;
				s_last_dirty_pct = 0U;
				s_last_blit_us = get_ticks_us() - t0;
				(void)VA_Srelease(1, s_vc_handle);
				return 0U;
			}
			min_y = PPC_LCD_H;
			max_y = 0UL;
			for (i = 0U; i < s_dirty_count; i++)
			{
				if (s_dirty_rects[i].y0 < min_y) min_y = s_dirty_rects[i].y0;
				if (s_dirty_rects[i].y1 > max_y) max_y = s_dirty_rects[i].y1;
			}
		}

		{
			unsigned long h = max_y - min_y + 1UL;
			s_direct_active = 0U;
			s_bmp.vpData = (unsigned long)&s_back_fb[min_y * PPC_LCD_W];
			s_bmp.iWidth = (signed long)PPC_LCD_W;
			s_bmp.iHeight = (signed long)h;
			st = VA_BlitBitmap(1, s_vc_handle, (unsigned long)&s_bmp,
				0, (signed long)min_y, 0, 0, 0, 0, 0UL);
			s_bmp.vpData = (unsigned long)&s_back_fb[0];
			if (st == 0U)
			{
				s_dirty_full = 0U;
				s_dirty_count = 0U;
			}
			s_last_dirty_chunks = (h * PPC_LCD_W) >> 4;
			s_last_dirty_pct = (unsigned short)((h * 100UL) / PPC_LCD_H);
			if ((s_last_dirty_pct == 0U) && (h > 0UL)) s_last_dirty_pct = 1U;
			if (s_last_dirty_pct > 100U) s_last_dirty_pct = 100U;
		}
		s_last_blit_us = get_ticks_us() - t0;
		(void)VA_Srelease(1, s_vc_handle);
		return st;
	}
}

unsigned short PpcHalDisp_PresentFull(void)
{
	return PpcHalDisp_PresentRect(0UL, 0UL, PPC_LCD_W - 1UL, PPC_LCD_H - 1UL, 1U);
}
