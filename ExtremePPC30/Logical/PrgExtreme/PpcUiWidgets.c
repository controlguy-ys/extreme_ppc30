#include <stdio.h>
#include "PpcHalDisplay.h"
#include "PpcUiWidgets.h"
#include "PpcUiFont.h"

unsigned short PpcUi_NavBar(ppc_ui_ctx_t *ctx, unsigned short active_screen,
	unsigned short fps, unsigned char direct_fb, unsigned short dirty_pct, unsigned char web_active)
{
	static const char *const s_tabs[10] = { "MON", "SCOPE", "TWIN", "CTRL", "FLUID", "RAY", "LINUX", "DOS", "DOOM", "QUAKE" };
	static const signed long s_tab_x[10] = { 4, 57, 124, 183, 240, 307, 358, 425, 476, 535 };
	static const signed long s_tab_w[10] = { 50, 64, 56, 54, 64, 48, 64, 48, 56, 66 };
	unsigned short next_screen = active_screen;
	char dt_buf[24];
	char fps_buf[24];
	unsigned long fps_col;
	unsigned int i;

	PpcUi_FillRect(ctx, 0, 0, (signed long)ctx->w, 55, PPC_COL_NAV);
	PpcUi_FillRect(ctx, 0, 55, (signed long)ctx->w, 1, PPC_COL_BORDER);

	for (i = 0U; i < 10U; i++)
	{
		unsigned char active = (active_screen == (unsigned short)i) ? 1U : 0U;
		unsigned long bg = (active != 0U) ? PPC_COL_ORANGE : PPC_COL_SURFACE2;
		unsigned long border = (active != 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI;
		unsigned long fg = (active != 0U) ? PPC_COL_BLACK : PPC_COL_TEXT;

		PpcUi_FillRoundRect(ctx, s_tab_x[i], 8, s_tab_w[i], 40, 6, bg);
		if (active == 0U)
		{
			PpcUi_DrawRoundRect(ctx, s_tab_x[i], 8, s_tab_w[i], 40, 6, border);
		}
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h,
			s_tab_x[i], 8, s_tab_w[i], 40, s_tabs[i], 2UL, fg);

		if ((ctx->touch != 0) && (ctx->touch->just_pressed != 0U) &&
			(PpcUi_HitTest(ctx->touch, s_tab_x[i], 8, s_tab_w[i], 40) != 0U))
		{
			next_screen = (unsigned short)i;
		}
	}

	/* Dirty-tile percentage pill */
	if (dirty_pct <= 100U)
	{
		unsigned long dt_col = (dirty_pct <= 25U) ? PPC_COL_CYAN :
			((dirty_pct <= 60U) ? PPC_COL_YELLOW : PPC_COL_ORANGE);
		snprintf(dt_buf, sizeof(dt_buf), "DT %u%%", (unsigned int)dirty_pct);
		PpcUi_FillRoundRect(ctx, 614, 12, 84, 32, 6, PPC_COL_SURFACE2);
		PpcUi_DrawRoundRect(ctx, 614, 12, 84, 32, 6, PPC_COL_BORDER);
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 614, 12, 84, 32, dt_buf, 2UL, dt_col);
	}

	/* FPS pill */
	snprintf(fps_buf, sizeof(fps_buf), "%u FPS", (unsigned int)fps);
	fps_col = (fps >= 40U) ? PPC_COL_GREEN : ((fps >= 20U) ? PPC_COL_YELLOW : PPC_COL_ORANGE);
	PpcUi_FillRoundRect(ctx, 702, 12, 82, 32, 6, PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, 702, 12, 82, 32, 6, PPC_COL_BORDER);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 702, 12, 82, 32, fps_buf, 2UL, fps_col);

	/* HW / VA indicator */
	PpcUi_FillRoundRect(ctx, 788, 12, 38, 32, 6,
		(direct_fb != 0U) ? 0xFF132D22UL : PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, 788, 12, 38, 32, 6,
		(direct_fb != 0U) ? PPC_COL_GREEN : PPC_COL_YELLOW);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 788, 12, 38, 32,
		(direct_fb != 0U) ? "HW" : "VA", 2UL,
		(direct_fb != 0U) ? PPC_COL_GREEN : PPC_COL_YELLOW);

	/* WEB :8080 active indicator */
	PpcUi_FillRoundRect(ctx, 830, 12, 48, 32, 6,
		(web_active != 0U) ? 0xFF122838UL : PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, 830, 12, 48, 32, 6,
		(web_active != 0U) ? PPC_COL_CYAN : PPC_COL_BORDER);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 830, 12, 48, 32,
		"WEB", 2UL, (web_active != 0U) ? PPC_COL_CYAN : PPC_COL_MUTED);

	/* Right-aligned brand badge (scale 2 -> 130x26 centered vertically at y=14) */
	PpcUi_DrawBrandBadge(ctx, 884, 14, 2UL);

	return next_screen;
}

void PpcUi_NavBarUpdateStats(ppc_ui_ctx_t *ctx, unsigned short fps, unsigned short dirty_pct, unsigned char web_active)
{
	char dt_buf[24];
	char fps_buf[24];
	unsigned long fps_col;

	PpcUi_FillRect(ctx, 612, 10, 174, 36, PPC_COL_NAV);
	if (dirty_pct <= 100U)
	{
		unsigned long dt_col = (dirty_pct <= 25U) ? PPC_COL_CYAN :
			((dirty_pct <= 60U) ? PPC_COL_YELLOW : PPC_COL_ORANGE);
		snprintf(dt_buf, sizeof(dt_buf), "DT %u%%", (unsigned int)dirty_pct);
		PpcUi_FillRoundRect(ctx, 614, 12, 84, 32, 6, PPC_COL_SURFACE2);
		PpcUi_DrawRoundRect(ctx, 614, 12, 84, 32, 6, PPC_COL_BORDER);
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 614, 12, 84, 32, dt_buf, 2UL, dt_col);
	}
	snprintf(fps_buf, sizeof(fps_buf), "%u FPS", (unsigned int)fps);
	fps_col = (fps >= 40U) ? PPC_COL_GREEN : ((fps >= 20U) ? PPC_COL_YELLOW : PPC_COL_ORANGE);
	PpcUi_FillRoundRect(ctx, 702, 12, 82, 32, 6, PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, 702, 12, 82, 32, 6, PPC_COL_BORDER);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 702, 12, 82, 32, fps_buf, 2UL, fps_col);

	PpcUi_FillRect(ctx, 828, 10, 52, 36, PPC_COL_NAV);
	PpcUi_FillRoundRect(ctx, 830, 12, 48, 32, 6,
		(web_active != 0U) ? 0xFF122838UL : PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, 830, 12, 48, 32, 6,
		(web_active != 0U) ? PPC_COL_CYAN : PPC_COL_BORDER);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 830, 12, 48, 32,
		"WEB", 2UL, (web_active != 0U) ? PPC_COL_CYAN : PPC_COL_MUTED);

	PpcHalDisp_AddDirtyRect(612, 10, 268, 36);
}

void PpcUi_Card(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *title)
{
	PpcUi_FillRoundRect(ctx, x, y, w, h, 8, PPC_COL_SURFACE);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 8, PPC_COL_BORDER);
	if ((title != 0) && (title[0] != 0))
	{
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + 14, y + 12, title, 2UL, PPC_COL_MUTED);
		PpcUi_FillRect(ctx, x + 14, y + 32, w - 28, 1, PPC_COL_BORDER);
	}
}

unsigned char PpcUi_Button(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *label, unsigned long accent_col)
{
	unsigned char pressed = 0U;
	unsigned char tapped = 0U;
	unsigned long bg = PPC_COL_SURFACE2;
	unsigned long border = accent_col;
	unsigned long fg = PPC_COL_TEXT;

	if (ctx->touch != 0)
	{
		unsigned char inside = PpcUi_HitTest(ctx->touch, x, y, w, h);
		if ((ctx->touch->down != 0U) && (inside != 0U))
		{
			pressed = 1U;
			bg = accent_col;
			fg = PPC_COL_BLACK;
		}
		if ((ctx->touch->just_pressed != 0U) && (inside != 0U))
		{
			tapped = 1U;
		}
	}

	PpcUi_FillRoundRect(ctx, x, y, w, h, 6, bg);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 6, (pressed != 0U) ? PPC_COL_WHITE : border);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, x, y, w, h, label, 2UL, fg);
	return tapped;
}

unsigned char PpcUi_Toggle(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *label_on, const char *label_off,
	unsigned char *state, unsigned long on_col)
{
	unsigned char changed = 0U;
	unsigned char is_on = ((state != 0) && (*state != 0U)) ? 1U : 0U;
	unsigned long bg;
	unsigned long border;
	unsigned long fg;

	if ((ctx->touch != 0) && (ctx->touch->just_pressed != 0U) &&
		(PpcUi_HitTest(ctx->touch, x, y, w, h) != 0U) && (state != 0))
	{
		*state = (is_on != 0U) ? 0U : 1U;
		is_on = *state;
		changed = 1U;
	}

	bg = (is_on != 0U) ? on_col : PPC_COL_SURFACE2;
	border = (is_on != 0U) ? on_col : PPC_COL_BORDER_HI;
	fg = (is_on != 0U) ? PPC_COL_BLACK : PPC_COL_TEXT;

	PpcUi_FillRoundRect(ctx, x, y, w, h, 6, bg);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 6, border);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, x, y, w, h,
		(is_on != 0U) ? label_on : label_off, 2UL, fg);
	return changed;
}

unsigned char PpcUi_Slider(ppc_ui_ctx_t *ctx, signed long id,
	signed long x, signed long y, signed long w, signed long h,
	const char *label, float *value, float min_val, float max_val,
	const char *val_str, unsigned long fill_col)
{
	unsigned char changed = 0U;
	signed long track_x = x;
	signed long track_w = w;
	signed long track_y = y + 26;
	signed long track_h = h - 30;
	float norm;
	signed long fill_w;
	signed long knob_x;

	if ((value == 0) || (max_val <= min_val) || (track_w <= 16))
	{
		return 0U;
	}

	if (ctx->touch != 0)
	{
		if ((ctx->touch->just_pressed != 0U) &&
			(PpcUi_HitTest(ctx->touch, x - 6, y, w + 12, h + 6) != 0U))
		{
			ctx->active_id = (signed short)id;
		}
		if ((ctx->touch->down != 0U) && (ctx->active_id == (signed short)id))
		{
			float ratio = (float)(ctx->touch->x - track_x) / (float)track_w;
			if (ratio < 0.0f) ratio = 0.0f;
			if (ratio > 1.0f) ratio = 1.0f;
			*value = min_val + (ratio * (max_val - min_val));
			changed = 1U;
		}
	}

	if (*value < min_val) *value = min_val;
	if (*value > max_val) *value = max_val;
	norm = (*value - min_val) / (max_val - min_val);
	fill_w = (signed long)(norm * (float)track_w);
	if (fill_w < 0) fill_w = 0;
	if (fill_w > track_w) fill_w = track_w;

	/* Label left + value right */
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y + 4, label, 2UL, PPC_COL_MUTED);
	if (val_str != 0)
	{
		unsigned long vw = PpcUiFont_MeasureWidth(val_str, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y + 4,
			val_str, 2UL, PPC_COL_TEXT);
	}

	/* Track */
	PpcUi_FillRoundRect(ctx, track_x, track_y, track_w, track_h, 6, PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, track_x, track_y, track_w, track_h, 6, PPC_COL_BORDER);
	if (fill_w > 4)
	{
		PpcUi_FillRoundRect(ctx, track_x + 2, track_y + 2, fill_w - 4, track_h - 4, 4, fill_col);
	}

	/* Thumb knob */
	knob_x = track_x + fill_w;
	if (knob_x < (track_x + 8)) knob_x = track_x + 8;
	if (knob_x > (track_x + track_w - 8)) knob_x = track_x + track_w - 8;
	PpcUi_FillRoundRect(ctx, knob_x - 8, track_y - 3, 16, track_h + 6, 4, PPC_COL_WHITE);
	PpcUi_DrawRoundRect(ctx, knob_x - 8, track_y - 3, 16, track_h + 6, 4,
		(ctx->active_id == (signed short)id) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI);

	return changed;
}

void PpcUi_ArcGauge(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r_outer, signed long thick,
	float value, float min_val, float max_val, float marker_val,
	unsigned long arc_col, const char *value_str, const char *unit_str)
{
	float norm = 0.0f;
	unsigned int sweep_deg;

	if (max_val > min_val)
	{
		norm = (value - min_val) / (max_val - min_val);
		if (norm < 0.0f) norm = 0.0f;
		if (norm > 1.0f) norm = 1.0f;
	}
	sweep_deg = (unsigned int)(norm * 270.0f);

	/* Background 270-degree track (135 deg bottom-left clockwise to 45 deg bottom-right) */
	PpcUi_DrawRingArc(ctx, cx, cy, r_outer, thick, 135U, 270U, PPC_COL_SURFACE2);
	if (sweep_deg > 1U)
	{
		PpcUi_DrawRingArc(ctx, cx, cy, r_outer, thick, 135U, sweep_deg, arc_col);
	}

	/* Optional setpoint marker tick */
	if ((marker_val >= min_val) && (marker_val <= max_val) && (max_val > min_val))
	{
		float mnorm = (marker_val - min_val) / (max_val - min_val);
		unsigned int mdeg = (135U + (unsigned int)(mnorm * 270.0f)) % 360U;
		unsigned int a256 = (mdeg * 256U) / 360U;
		signed long cosv = (signed long)PpcUi_CosQ14(a256);
		signed long sinv = (signed long)PpcUi_SinQ14(a256);
		signed long r0 = r_outer - thick - 4;
		signed long r1 = r_outer + 3;
		PpcUi_DrawLineThick(ctx,
			cx + ((cosv * r0) >> 14), cy + ((sinv * r0) >> 14),
			cx + ((cosv * r1) >> 14), cy + ((sinv * r1) >> 14),
			3, PPC_COL_ORANGE);
	}

	if (value_str != 0)
	{
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h,
			cx - 60, cy - 22, 120, 32, value_str, 3UL, PPC_COL_TEXT);
	}
	if (unit_str != 0)
	{
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h,
			cx - 40, cy + 14, 80, 20, unit_str, 2UL, PPC_COL_MUTED);
	}
}

void PpcUi_Scope(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h,
	const float *ch1, const float *ch2, unsigned int count, unsigned int head,
	float min1, float max1, float min2, float max2,
	unsigned long col1, unsigned long col2, unsigned char show_ch2,
	const char *legend1, const char *legend2)
{
	signed long i;
	signed long py_prev1 = 0;
	signed long py_prev2 = 0;
	signed long px_prev = 0;
	float inv1 = (max1 > min1) ? (1.0f / (max1 - min1)) : 1.0f;
	float inv2 = (max2 > min2) ? (1.0f / (max2 - min2)) : 1.0f;

	PpcUi_FillRoundRect(ctx, x, y, w, h, 6, PPC_COL_BG);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 6, PPC_COL_BORDER);

	/* Grid lines (4 horizontal, 8 vertical) */
	for (i = 1; i < 4; i++)
	{
		signed long gy = y + ((h * i) / 4);
		PpcUi_FillRect(ctx, x + 2, gy, w - 4, 1, 0xFF1A222CUL);
	}
	for (i = 1; i < 8; i++)
	{
		signed long gx = x + ((w * i) / 8);
		PpcUi_FillRect(ctx, gx, y + 2, 1, h - 4, 0xFF1A222CUL);
	}

	if ((ch1 != 0) && (count >= 2U))
	{
		signed long plot_w = w - 8;
		signed long plot_h = h - 12;
		signed long ox = x + 4;
		signed long oy = y + 6;
		unsigned int k;

		for (k = 0U; k < count; k++)
		{
			unsigned int idx = (head + k) % count;
			signed long px = ox + (signed long)((k * (unsigned int)plot_w) / (count - 1U));
			float n1 = (ch1[idx] - min1) * inv1;
			signed long py1;

			if (n1 < 0.0f) n1 = 0.0f;
			if (n1 > 1.0f) n1 = 1.0f;
			py1 = oy + plot_h - (signed long)(n1 * (float)plot_h);

			if (k > 0U)
			{
				PpcUi_DrawLineThick(ctx, px_prev, py_prev1, px, py1, 2, col1);
			}
			py_prev1 = py1;

			if ((show_ch2 != 0U) && (ch2 != 0))
			{
				float n2 = (ch2[idx] - min2) * inv2;
				signed long py2;
				if (n2 < 0.0f) n2 = 0.0f;
				if (n2 > 1.0f) n2 = 1.0f;
				py2 = oy + plot_h - (signed long)(n2 * (float)plot_h);
				if (k > 0U)
				{
					PpcUi_DrawLineThick(ctx, px_prev, py_prev2, px, py2, 2, col2);
				}
				py_prev2 = py2;
			}
			px_prev = px;
		}
	}

	if (legend1 != 0)
	{
		PpcUi_FillRect(ctx, x + 10, y + 10, 12, 4, col1);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + 28, y + 6, legend1, 1UL, col1);
	}
	if ((show_ch2 != 0U) && (legend2 != 0))
	{
		PpcUi_FillRect(ctx, x + 106, y + 10, 12, 4, col2);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + 124, y + 6, legend2, 1UL, col2);
	}
}

void PpcUi_Spectrum(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h,
	const unsigned char *bins, const unsigned char *peaks, unsigned int bin_count,
	unsigned long bar_col, unsigned long peak_col)
{
	unsigned int i;
	signed long plot_h = h - 28;
	signed long base_y = y + 8 + plot_h;
	signed long slot_w;
	signed long bar_w;

	PpcUi_FillRoundRect(ctx, x, y, w, h, 6, PPC_COL_BG);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 6, PPC_COL_BORDER);
	if ((bins == 0) || (bin_count == 0U) || (plot_h <= 10))
	{
		return;
	}

	slot_w = (w - 16) / (signed long)bin_count;
	bar_w = slot_w - 8;
	if (bar_w < 4) bar_w = 4;

	for (i = 0U; i < bin_count; i++)
	{
		signed long bx = x + 8 + ((signed long)i * slot_w) + 4;
		signed long bh = ((signed long)bins[i] * plot_h) / 100;
		char lbl[4];

		if (bh > plot_h) bh = plot_h;
		if (bh < 0) bh = 0;
		PpcUi_FillRect(ctx, bx, y + 8, bar_w, plot_h, 0xFF141A22UL);
		if (bh > 0)
		{
			unsigned long col = (bins[i] >= 80U) ? PPC_COL_ORANGE : bar_col;
			PpcUi_FillRect(ctx, bx, base_y - bh, bar_w, bh, col);
		}
		if (peaks != 0)
		{
			signed long ph = ((signed long)peaks[i] * plot_h) / 100;
			if (ph > plot_h) ph = plot_h;
			if (ph > 2)
			{
				PpcUi_FillRect(ctx, bx, base_y - ph, bar_w, 3, peak_col);
			}
		}
		snprintf(lbl, sizeof(lbl), "%u", i + 1U);
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, bx, base_y + 4, bar_w, 14, lbl, 1UL, PPC_COL_MUTED);
	}
}
