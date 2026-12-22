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

static unsigned long s_back_fb[PPC_LCD_W * PPC_LCD_H] __attribute__((aligned(64)));
static sVCBitmap s_bmp;
static VCHANDLE s_vc_handle = 0UL;
static unsigned char s_is_arsim = 1U;
static unsigned char s_direct_active = 0U;
static unsigned char s_prev_vnc_connected = 0U;
static unsigned char s_vnc_just_connected = 0U;
static unsigned long s_last_blit_us = 0UL;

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
	s_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	s_direct_active = 0U;
	s_prev_vnc_connected = 0U;
	s_vnc_just_connected = 0U;
	s_last_blit_us = 0UL;
}

void PpcHalDisp_Exit(void)
{
	s_vc_handle = 0UL;
	s_direct_active = 0U;
	s_prev_vnc_connected = 0U;
	s_vnc_just_connected = 0U;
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
	s_last_blit_us = get_ticks_us() - t0;
	(void)VA_Srelease(1, s_vc_handle);
	return st;
}

unsigned short PpcHalDisp_PresentFull(void)
{
	return PpcHalDisp_PresentRect(0UL, 0UL, PPC_LCD_W - 1UL, PPC_LCD_H - 1UL, 1U);
}
