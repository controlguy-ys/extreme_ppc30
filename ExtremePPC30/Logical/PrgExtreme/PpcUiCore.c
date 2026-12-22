#include "PpcUiCore.h"
#include "PpcUiFont.h"

/* 64-entry quarter-wave Q14 sine table (0..90 deg inclusive) */
static const unsigned short s_sin_q14_q[65] =
{
	    0,   402,   804,  1205,  1606,  2006,  2404,  2801,
	 3196,  3590,  3981,  4370,  4756,  5139,  5520,  5897,
	 6270,  6639,  7005,  7366,  7723,  8076,  8423,  8765,
	 9102,  9434,  9760, 10080, 10394, 10702, 11003, 11297,
	11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395,
	13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
	15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986,
	16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
	16384
};

signed short PpcUi_SinQ14(unsigned int angle256)
{
	unsigned int a = angle256 & 255U;
	if (a < 64U)
	{
		return (signed short)s_sin_q14_q[a];
	}
	if (a < 128U)
	{
		return (signed short)s_sin_q14_q[128U - a];
	}
	if (a < 192U)
	{
		return -(signed short)s_sin_q14_q[a - 128U];
	}
	return -(signed short)s_sin_q14_q[256U - a];
}

signed short PpcUi_CosQ14(unsigned int angle256)
{
	return PpcUi_SinQ14(angle256 + 64U);
}

static inline void put_pixel(ppc_ui_ctx_t *ctx, signed long x, signed long y, unsigned long color)
{
	if ((x >= 0) && (x < (signed long)ctx->w) && (y >= 0) && (y < (signed long)ctx->h))
	{
		ctx->fb[((unsigned long)y * ctx->w) + (unsigned long)x] = color;
	}
}

void PpcUi_InitContext(ppc_ui_ctx_t *ctx, unsigned long *fb,
	unsigned long w, unsigned long h, const ppc_touch_state_t *touch)
{
	ctx->fb = fb;
	ctx->w = w;
	ctx->h = h;
	ctx->touch = touch;
	ctx->active_id = 0;
}

void PpcUi_Clear(ppc_ui_ctx_t *ctx, unsigned long color)
{
	unsigned long total = ctx->w * ctx->h;
	unsigned long pairs = total >> 2;
	unsigned long long c64 = ((unsigned long long)color << 32) | (unsigned long long)color;
	unsigned long long *p64 = (unsigned long long *)ctx->fb;
	unsigned long i;

	for (i = 0UL; i < pairs; i++)
	{
		p64[0] = c64;
		p64[1] = c64;
		p64 += 2;
	}
	for (i = pairs << 2; i < total; i++)
	{
		ctx->fb[i] = color;
	}
}

void PpcUi_FillRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned long color)
{
	signed long x0 = x;
	signed long y0 = y;
	signed long x1 = x + w;
	signed long y1 = y + h;
	signed long py;
	signed long px;

	if ((w <= 0) || (h <= 0))
	{
		return;
	}
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (signed long)ctx->w) x1 = (signed long)ctx->w;
	if (y1 > (signed long)ctx->h) y1 = (signed long)ctx->h;
	for (py = y0; py < y1; py++)
	{
		unsigned long *row = ctx->fb + ((unsigned long)py * ctx->w);
		for (px = x0; px < x1; px++)
		{
			row[(unsigned long)px] = color;
		}
	}
}

void PpcUi_DrawRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long thick, unsigned long color)
{
	if ((w <= 0) || (h <= 0) || (thick <= 0))
	{
		return;
	}
	PpcUi_FillRect(ctx, x, y, w, thick, color);
	PpcUi_FillRect(ctx, x, y + h - thick, w, thick, color);
	PpcUi_FillRect(ctx, x, y + thick, thick, h - (thick * 2), color);
	PpcUi_FillRect(ctx, x + w - thick, y + thick, thick, h - (thick * 2), color);
}

void PpcUi_FillRoundRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long radius, unsigned long color)
{
	signed long r = radius;
	signed long py;
	signed long px;

	if ((w <= 0) || (h <= 0))
	{
		return;
	}
	if (r < 0) r = 0;
	if (r > (w / 2)) r = w / 2;
	if (r > (h / 2)) r = h / 2;
	if (r <= 1)
	{
		PpcUi_FillRect(ctx, x, y, w, h, color);
		return;
	}

	/* Middle solid strip */
	PpcUi_FillRect(ctx, x, y + r, w, h - (r * 2), color);
	/* Top and bottom rounded strips */
	for (py = 0; py < r; py++)
	{
		signed long dy = r - py;
		signed long dx = 0;
		signed long r2 = r * r;
		while (((dx + 1) * (dx + 1) + (dy * dy)) <= r2)
		{
			dx++;
		}
		{
			signed long inset = r - dx;
			signed long row_w = w - (inset * 2);
			signed long y_top = y + py;
			signed long y_bot = y + h - 1 - py;
			if ((y_top >= 0) && (y_top < (signed long)ctx->h))
			{
				unsigned long *rt = ctx->fb + ((unsigned long)y_top * ctx->w);
				signed long sx = x + inset;
				signed long ex = sx + row_w;
				if (sx < 0) sx = 0;
				if (ex > (signed long)ctx->w) ex = (signed long)ctx->w;
				for (px = sx; px < ex; px++) rt[(unsigned long)px] = color;
			}
			if ((y_bot >= 0) && (y_bot < (signed long)ctx->h))
			{
				unsigned long *rb = ctx->fb + ((unsigned long)y_bot * ctx->w);
				signed long sx = x + inset;
				signed long ex = sx + row_w;
				if (sx < 0) sx = 0;
				if (ex > (signed long)ctx->w) ex = (signed long)ctx->w;
				for (px = sx; px < ex; px++) rb[(unsigned long)px] = color;
			}
		}
	}
}

void PpcUi_DrawRoundRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long radius, unsigned long color)
{
	signed long r = radius;
	signed long py;

	if ((w <= 2) || (h <= 2))
	{
		return;
	}
	if (r < 0) r = 0;
	if (r > (w / 2)) r = w / 2;
	if (r > (h / 2)) r = h / 2;
	if (r <= 1)
	{
		PpcUi_DrawRect(ctx, x, y, w, h, 1, color);
		return;
	}

	PpcUi_FillRect(ctx, x + r, y, w - (r * 2), 1, color);
	PpcUi_FillRect(ctx, x + r, y + h - 1, w - (r * 2), 1, color);
	PpcUi_FillRect(ctx, x, y + r, 1, h - (r * 2), color);
	PpcUi_FillRect(ctx, x + w - 1, y + r, 1, h - (r * 2), color);

	for (py = 0; py < r; py++)
	{
		signed long dy = r - py;
		signed long dx = 0;
		signed long r2 = r * r;
		signed long inset;
		while (((dx + 1) * (dx + 1) + (dy * dy)) <= r2)
		{
			dx++;
		}
		inset = r - dx;
		put_pixel(ctx, x + inset, y + py, color);
		put_pixel(ctx, x + w - 1 - inset, y + py, color);
		put_pixel(ctx, x + inset, y + h - 1 - py, color);
		put_pixel(ctx, x + w - 1 - inset, y + h - 1 - py, color);
	}
}

void PpcUi_FillRectAlpha(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned long color, unsigned char alpha)
{
	signed long x0 = x;
	signed long y0 = y;
	signed long x1 = x + w;
	signed long y1 = y + h;
	unsigned long sr = (color >> 16) & 0xFFUL;
	unsigned long sg = (color >> 8) & 0xFFUL;
	unsigned long sb = color & 0xFFUL;
	unsigned long a = (unsigned long)alpha;
	unsigned long ia = 255UL - a;
	signed long py;
	signed long px;

	if ((w <= 0) || (h <= 0))
	{
		return;
	}
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (signed long)ctx->w) x1 = (signed long)ctx->w;
	if (y1 > (signed long)ctx->h) y1 = (signed long)ctx->h;

	for (py = y0; py < y1; py++)
	{
		unsigned long *row = ctx->fb + ((unsigned long)py * ctx->w);
		for (px = x0; px < x1; px++)
		{
			unsigned long dst = row[(unsigned long)px];
			unsigned long dr = (((dst >> 16) & 0xFFUL) * ia + sr * a) >> 8;
			unsigned long dg = (((dst >> 8) & 0xFFUL) * ia + sg * a) >> 8;
			unsigned long db = ((dst & 0xFFUL) * ia + sb * a) >> 8;
			row[(unsigned long)px] = 0xFF000000UL | (dr << 16) | (dg << 8) | db;
		}
	}
}

void PpcUi_DrawLine(ppc_ui_ctx_t *ctx, signed long x0, signed long y0,
	signed long x1, signed long y1, unsigned long color)
{
	signed long dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
	signed long sx = (x0 < x1) ? 1 : -1;
	signed long dy = (y1 >= y0) ? (y0 - y1) : (y1 - y0);
	signed long sy = (y0 < y1) ? 1 : -1;
	signed long err = dx + dy;

	for (;;)
	{
		put_pixel(ctx, x0, y0, color);
		if ((x0 == x1) && (y0 == y1))
		{
			break;
		}
		{
			signed long e2 = err * 2;
			if (e2 >= dy)
			{
				err += dy;
				x0 += sx;
			}
			if (e2 <= dx)
			{
				err += dx;
				y0 += sy;
			}
		}
	}
}

void PpcUi_DrawLineThick(ppc_ui_ctx_t *ctx, signed long x0, signed long y0,
	signed long x1, signed long y1, signed long thick, unsigned long color)
{
	signed long half = thick / 2;
	signed long dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
	signed long dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
	signed long i;

	if (thick <= 1)
	{
		PpcUi_DrawLine(ctx, x0, y0, x1, y1, color);
		return;
	}
	if (dx >= dy)
	{
		for (i = -half; i <= (thick - 1 - half); i++)
		{
			PpcUi_DrawLine(ctx, x0, y0 + i, x1, y1 + i, color);
		}
	}
	else
	{
		for (i = -half; i <= (thick - 1 - half); i++)
		{
			PpcUi_DrawLine(ctx, x0 + i, y0, x1 + i, y1, color);
		}
	}
}

void PpcUi_FillCircle(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r, unsigned long color)
{
	signed long r2 = r * r;
	signed long dy;

	if (r <= 0)
	{
		return;
	}
	for (dy = -r; dy <= r; dy++)
	{
		signed long py = cy + dy;
		signed long dx_max;
		if ((py < 0) || (py >= (signed long)ctx->h))
		{
			continue;
		}
		dx_max = 0;
		while (((dx_max + 1) * (dx_max + 1) + (dy * dy)) <= r2)
		{
			dx_max++;
		}
		{
			signed long sx = cx - dx_max;
			signed long ex = cx + dx_max + 1;
			signed long px;
			unsigned long *row = ctx->fb + ((unsigned long)py * ctx->w);
			if (sx < 0) sx = 0;
			if (ex > (signed long)ctx->w) ex = (signed long)ctx->w;
			for (px = sx; px < ex; px++)
			{
				row[(unsigned long)px] = color;
			}
		}
	}
}

void PpcUi_DrawCircle(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r, unsigned long color)
{
	signed long x = r;
	signed long y = 0;
	signed long err = 1 - x;

	if (r <= 0)
	{
		return;
	}
	while (x >= y)
	{
		put_pixel(ctx, cx + x, cy + y, color);
		put_pixel(ctx, cx + y, cy + x, color);
		put_pixel(ctx, cx - y, cy + x, color);
		put_pixel(ctx, cx - x, cy + y, color);
		put_pixel(ctx, cx - x, cy - y, color);
		put_pixel(ctx, cx - y, cy - x, color);
		put_pixel(ctx, cx + y, cy - x, color);
		put_pixel(ctx, cx + x, cy - y, color);
		y++;
		if (err < 0)
		{
			err += (2 * y) + 1;
		}
		else
		{
			x--;
			err += (2 * (y - x)) + 1;
		}
	}
}

void PpcUi_DrawRingArc(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r_outer, signed long thick,
	unsigned int start_deg, unsigned int sweep_deg, unsigned long color)
{
	/* Stamp overlapping discs along the arc path (fast, smooth, zero trig per pixel) */
	signed long dot_r = (thick + 1) / 2;
	signed long r_mid = r_outer - (thick / 2);
	unsigned int steps;
	unsigned int i;

	if ((r_outer <= 0) || (thick <= 0) || (sweep_deg == 0U))
	{
		return;
	}
	if (r_mid < 1) r_mid = 1;
	if (dot_r < 1) dot_r = 1;
	steps = (sweep_deg * 2U) / 3U;
	if (steps < 4U) steps = 4U;

	for (i = 0U; i <= steps; i++)
	{
		unsigned int deg = (start_deg + ((sweep_deg * i) / steps)) % 360U;
		unsigned int a256 = (deg * 256U) / 360U;
		signed long px = cx + (((signed long)PpcUi_CosQ14(a256) * r_mid) >> 14);
		signed long py = cy + (((signed long)PpcUi_SinQ14(a256) * r_mid) >> 14);
		PpcUi_FillCircle(ctx, px, py, dot_r, color);
	}
}

void PpcUi_DrawBrandBadge(ppc_ui_ctx_t *ctx, signed long x, signed long y, unsigned long scale)
{
	static const char brand[] = "B&R PPC30";
	unsigned long ps = (scale == 0UL) ? 1UL : scale;
	unsigned long tw = PpcUiFont_MeasureWidth(brand, ps);
	unsigned long gh = 7UL * ps;
	unsigned long pad_x = 4UL * ps;
	unsigned long pad_y = 3UL * ps;
	unsigned long accent_w = 2UL * ps;
	unsigned long border = (ps > 1UL) ? (ps - 1UL) : 1UL;
	unsigned long bw = accent_w + pad_x + tw + pad_x;
	unsigned long bh = pad_y + gh + pad_y;
	unsigned long tx = (unsigned long)x + accent_w + pad_x;
	unsigned long ty = (unsigned long)y + pad_y;

	PpcUi_FillRect(ctx, x, y, (signed long)bw, (signed long)bh, PPC_COL_NAV);
	PpcUi_DrawRect(ctx, x, y, (signed long)bw, (signed long)bh, (signed long)border, PPC_COL_ORANGE);
	PpcUi_FillRect(ctx, x, y, (signed long)accent_w, (signed long)bh, PPC_COL_ORANGE);

	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, (signed long)tx, (signed long)ty, "B&R", ps, PPC_COL_ORANGE);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, (signed long)(tx + (4UL * 6UL * ps)), (signed long)ty, "PPC30", ps, PPC_COL_WHITE);
}

unsigned char PpcUi_HitTest(const ppc_touch_state_t *t,
	signed long x, signed long y, signed long w, signed long h)
{
	if (t == 0)
	{
		return 0U;
	}
	return ((t->x >= x) && (t->x < (x + w)) && (t->y >= y) && (t->y < (y + h))) ? 1U : 0U;
}
