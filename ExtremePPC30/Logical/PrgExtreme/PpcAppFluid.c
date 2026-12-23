#include <math.h>
#include <stdio.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiFont.h"
#include "PpcUiWidgets.h"
#include "PpcAppFluid.h"

enum
{
	FL_W = 80,
	FL_H = 56,
	FL_N = (FL_W * FL_H),
	FL_VP_X = 22,
	FL_VP_Y = 104,
	FL_VP_W = 640, /* 80 * 8 */
	FL_VP_H = 448  /* 56 * 8 */
};

static inline int fidx(int x, int y) { return (y * FL_W) + x; }

static float s_u[FL_N], s_v[FL_N], s_u0[FL_N], s_v0[FL_N];
static float s_d[FL_N], s_d0[FL_N];
static float s_p[FL_N], s_div[FL_N], s_curl[FL_N];
static unsigned char s_solid[FL_N];
static unsigned long s_turbo[256];

static unsigned short s_preset = 0U; /* 0=TUNNEL, 1=DUAL JET, 2=TANK */
static unsigned char s_tool_wall = 0U;
static float s_vorticity = 7.0f;
static float s_jet_speed = 2.4f;
static float s_dissip = 0.992f;
static float s_time = 0.0f;
static float s_max_vel = 0.0f;
static unsigned long s_solver_us = 0UL;

static unsigned char s_prev_down = 0U;
static signed short s_prev_tx = 0;
static signed short s_prev_ty = 0;

static void build_turbo_lut(void)
{
	static const unsigned char stops[7][3] =
	{
		{  12,  16,  38 }, /* deep dark blue */
		{  38, 108, 232 }, /* cobalt */
		{  27, 208, 213 }, /* cyan */
		{ 149, 251,  81 }, /* lime */
		{ 250, 186,  57 }, /* amber */
		{ 228,  70,  10 }, /* orange-red */
		{ 255, 248, 214 }  /* hot core */
	};
	unsigned int i;
	for (i = 0U; i < 256U; i++)
	{
		float pos = ((float)i / 255.0f) * 6.0f;
		unsigned int seg = (unsigned int)pos;
		float t;
		unsigned long r, g, b;
		if (seg >= 6U) { seg = 5U; t = 1.0f; }
		else { t = pos - (float)seg; }
		r = (unsigned long)((float)stops[seg][0] + t * ((float)stops[seg + 1U][0] - (float)stops[seg][0]) + 0.5f);
		g = (unsigned long)((float)stops[seg][1] + t * ((float)stops[seg + 1U][1] - (float)stops[seg][1]) + 0.5f);
		b = (unsigned long)((float)stops[seg][2] + t * ((float)stops[seg + 1U][2] - (float)stops[seg][2]) + 0.5f);
		if (r > 255UL) r = 255UL;
		if (g > 255UL) g = 255UL;
		if (b > 255UL) b = 255UL;
		s_turbo[i] = 0xFF000000UL | (r << 16) | (g << 8) | b;
	}
}

static void add_disc_obstacle(int cx, int cy, int r)
{
	int x, y;
	int r2 = r * r;
	for (y = cy - r; y <= cy + r; y++)
	{
		if ((y <= 1) || (y >= (FL_H - 2))) continue;
		for (x = cx - r; x <= cx + r; x++)
		{
			if ((x <= 1) || (x >= (FL_W - 2))) continue;
			if (((x - cx) * (x - cx)) + ((y - cy) * (y - cy)) <= r2)
			{
				int id = fidx(x, y);
				s_solid[id] = 1U;
				s_u[id] = 0.0f;
				s_v[id] = 0.0f;
				s_d[id] = 0.0f;
			}
		}
	}
}

static void apply_preset(unsigned short preset)
{
	int x, y;
	s_preset = preset;
	memset(s_u, 0, sizeof(s_u));
	memset(s_v, 0, sizeof(s_v));
	memset(s_u0, 0, sizeof(s_u0));
	memset(s_v0, 0, sizeof(s_v0));
	memset(s_d, 0, sizeof(s_d));
	memset(s_d0, 0, sizeof(s_d0));
	memset(s_p, 0, sizeof(s_p));
	memset(s_div, 0, sizeof(s_div));
	memset(s_curl, 0, sizeof(s_curl));
	memset(s_solid, 0, sizeof(s_solid));
	s_time = 0.0f;

	/* Top and bottom walls */
	for (x = 0; x < FL_W; x++)
	{
		s_solid[fidx(x, 0)] = 1U;
		s_solid[fidx(x, FL_H - 1)] = 1U;
	}
	/* Side walls for TANK and DUAL JET (TUNNEL keeps open right outflow) */
	if (preset != 0U)
	{
		for (y = 0; y < FL_H; y++)
		{
			s_solid[fidx(0, y)] = 1U;
			s_solid[fidx(FL_W - 1, y)] = 1U;
		}
	}
	if (preset == 0U)
	{
		add_disc_obstacle(22, FL_H / 2, 5);
		/* Pre-initialize laminar tunnel flow so vortex street forms rapidly */
		for (y = 1; y < (FL_H - 1); y++)
		{
			for (x = 0; x < FL_W; x++)
			{
				int id = fidx(x, y);
				if (s_solid[id] == 0U)
				{
					s_u[id] = s_jet_speed * 0.65f;
				}
			}
		}
	}
	else if (preset == 1U)
	{
		add_disc_obstacle(FL_W / 2, FL_H / 2, 4);
	}
}

static void enforce_bounds(float *u, float *v)
{
	int x, y;
	for (y = 1; y < (FL_H - 1); y++)
	{
		for (x = 1; x < (FL_W - 1); x++)
		{
			if (s_solid[fidx(x, y)] != 0U)
			{
				u[fidx(x, y)] = 0.0f;
				v[fidx(x, y)] = 0.0f;
			}
		}
	}
	if (s_preset == 0U)
	{
		/* Open outflow on right boundary */
		for (y = 1; y < (FL_H - 1); y++)
		{
			u[fidx(FL_W - 1, y)] = u[fidx(FL_W - 2, y)];
			v[fidx(FL_W - 1, y)] = v[fidx(FL_W - 2, y)];
		}
	}
}

static void project_incompressible(void)
{
	int x, y, iter;
	for (y = 1; y < (FL_H - 1); y++)
	{
		for (x = 1; x < (FL_W - 1); x++)
		{
			int id = fidx(x, y);
			if (s_solid[id] != 0U) { s_div[id] = 0.0f; s_p[id] = 0.0f; continue; }
			s_div[id] = -0.5f * ((s_u[id + 1] - s_u[id - 1]) + (s_v[id + FL_W] - s_v[id - FL_W]));
			s_p[id] = 0.0f;
		}
	}

	/* 6-iteration Gauss-Seidel pressure projection */
	for (iter = 0; iter < 6; iter++)
	{
		for (y = 1; y < (FL_H - 1); y++)
		{
			for (x = 1; x < (FL_W - 1); x++)
			{
				int id = fidx(x, y);
				float sum;
				int cnt = 4;
				if (s_solid[id] != 0U) continue;
				sum = s_div[id];
				if (s_solid[id - 1] == 0U)    sum += s_p[id - 1];    else cnt--;
				if (s_solid[id + 1] == 0U)    sum += s_p[id + 1];    else cnt--;
				if (s_solid[id - FL_W] == 0U) sum += s_p[id - FL_W]; else cnt--;
				if (s_solid[id + FL_W] == 0U) sum += s_p[id + FL_W]; else cnt--;
				if (cnt > 0) s_p[id] = sum / (float)cnt;
			}
		}
	}

	for (y = 1; y < (FL_H - 1); y++)
	{
		for (x = 1; x < (FL_W - 1); x++)
		{
			int id = fidx(x, y);
			if (s_solid[id] != 0U) continue;
			s_u[id] -= 0.5f * (s_p[id + 1] - s_p[id - 1]);
			s_v[id] -= 0.5f * (s_p[id + FL_W] - s_p[id - FL_W]);
		}
	}
	enforce_bounds(s_u, s_v);
}

static void apply_vorticity(float dt)
{
	int x, y;
	if (s_vorticity <= 0.05f) return;

	for (y = 1; y < (FL_H - 1); y++)
	{
		for (x = 1; x < (FL_W - 1); x++)
		{
			int id = fidx(x, y);
			s_curl[id] = 0.5f * ((s_v[id + 1] - s_v[id - 1]) - (s_u[id + FL_W] - s_u[id - FL_W]));
		}
	}
	for (y = 2; y < (FL_H - 2); y++)
	{
		for (x = 2; x < (FL_W - 2); x++)
		{
			int id = fidx(x, y);
			float dx, dy, len;
			if (s_solid[id] != 0U) continue;
			dx = fabsf(s_curl[id + 1]) - fabsf(s_curl[id - 1]);
			dy = fabsf(s_curl[id + FL_W]) - fabsf(s_curl[id - FL_W]);
			len = sqrtf((dx * dx) + (dy * dy)) + 1.0e-5f;
			dx /= len; dy /= len;
			s_u[id] += dy * (-s_curl[id]) * s_vorticity * dt;
			s_v[id] += dx * ( s_curl[id]) * s_vorticity * dt;
		}
	}
}

static void advect_field(float *dst, const float *src, const float *u, const float *v, float dt, float decay)
{
	int x, y;
	float max_x = (float)(FL_W - 2) + 0.49f;
	float max_y = (float)(FL_H - 2) + 0.49f;
	for (y = 1; y < (FL_H - 1); y++)
	{
		for (x = 1; x < (FL_W - 1); x++)
		{
			int id = fidx(x, y);
			float px, py, fx, fy;
			int ix, iy;
			if (s_solid[id] != 0U) { dst[id] = 0.0f; continue; }
			px = (float)x - (dt * u[id] * 22.0f);
			py = (float)y - (dt * v[id] * 22.0f);
			if (px < 0.51f) px = 0.51f;
			if (px > max_x) px = max_x;
			if (py < 0.51f) py = 0.51f;
			if (py > max_y) py = max_y;
			ix = (int)px; iy = (int)py;
			fx = px - (float)ix; fy = py - (float)iy;
			{
				int i00 = fidx(ix, iy);
				float s0 = src[i00] + fx * (src[i00 + 1] - src[i00]);
				float s1 = src[i00 + FL_W] + fx * (src[i00 + FL_W + 1] - src[i00 + FL_W]);
				dst[id] = (s0 + fy * (s1 - s0)) * decay;
			}
		}
	}
}

static void inject_sources(void)
{
	int y;
	if (s_preset == 0U)
	{
		/* Wide multi-cell inflow with gentle oscillation to shed a strong von Karman street */
		float wobble = 0.55f * sinf(s_time * 3.8f);
		for (y = 1; y < (FL_H - 1); y++)
		{
			int band = ((y >= 16) && (y <= 40)) ? 1 : 0;
			int stripe = (((y / 3) & 1) == 0) ? 1 : 0;
			int x;
			s_u[fidx(0, y)] = s_jet_speed * 0.85f;
			s_v[fidx(0, y)] = wobble * (band ? 1.0f : 0.25f);
			for (x = 1; x <= 3; x++)
			{
				int id = fidx(x, y);
				if (s_solid[id] == 0U)
				{
					s_u[id] = s_jet_speed * (band ? 1.05f : 0.72f);
					s_v[id] = wobble * (band ? 0.9f : 0.2f);
					if (band != 0)
					{
						float dy = ((float)(y - 28)) / 12.0f;
						float env = 1.0f - (0.55f * dy * dy);
						s_d[id] = stripe ? (0.85f + 0.15f * env) : (0.38f + 0.22f * env);
					}
				}
			}
		}
	}
	else if (s_preset == 1U)
	{
		/* Opposing colliding jets */
		for (y = 20; y <= 28; y++)
		{
			s_u[fidx(3, y)] = s_jet_speed * 1.1f;
			s_d[fidx(3, y)] = 0.95f;
		}
		for (y = 28; y <= 36; y++)
		{
			s_u[fidx(FL_W - 4, y)] = -s_jet_speed * 1.1f;
			s_d[fidx(FL_W - 4, y)] = 0.85f;
		}
	}
}

void PpcAppFluid_Init(void)
{
	int i;
	build_turbo_lut();
	s_tool_wall = 0U;
	s_vorticity = 7.0f;
	s_jet_speed = 2.4f;
	s_dissip = 0.992f;
	s_max_vel = 0.0f;
	s_solver_us = 0UL;
	s_prev_down = 0U;
	apply_preset(0U);

	/* Pre-warm 110 frames so vortex street spans full wind tunnel on first open */
	for (i = 0; i < 110; i++)
	{
		PpcAppFluid_Step(0.03f);
	}
}

void PpcAppFluid_Step(float dt)
{
	unsigned long t0 = PpcHalTouch_GetTicksUs();
	int i;
	float mv = 0.0f;

	s_time += dt;
	inject_sources();
	apply_vorticity(dt);
	project_incompressible();

	memcpy(s_u0, s_u, sizeof(s_u));
	memcpy(s_v0, s_v, sizeof(s_v));
	memcpy(s_d0, s_d, sizeof(s_d));
	advect_field(s_u, s_u0, s_u0, s_v0, dt, 0.995f);
	advect_field(s_v, s_v0, s_u0, s_v0, dt, 0.995f);
	advect_field(s_d, s_d0, s_u0, s_v0, dt, s_dissip);
	project_incompressible();

	for (i = 0; i < FL_N; i++)
	{
		float sp = (s_u[i] * s_u[i]) + (s_v[i] * s_v[i]);
		if (sp > mv) mv = sp;
		if (s_d[i] > 1.0f) s_d[i] = 1.0f;
		if (s_d[i] < 0.0f) s_d[i] = 0.0f;
	}
	s_max_vel = sqrtf(mv);
	s_solver_us = PpcHalTouch_GetTicksUs() - t0;
}

static void render_fluid_viewport(ppc_ui_ctx_t *ctx)
{
	int gy, gx, sy, sx;
	/* Smooth 2x2 bilinear sub-interpolation per cell -> 4x4 pixel fills = 640x448 */
	for (gy = 0; gy < FL_H; gy++)
	{
		int gy1 = (gy + 1 < FL_H) ? (gy + 1) : gy;
		for (gx = 0; gx < FL_W; gx++)
		{
			int gx1 = (gx + 1 < FL_W) ? (gx + 1) : gx;
			int i00 = fidx(gx, gy);
			unsigned long solid_col = 0xFF4A5A6AUL;

			if (s_solid[i00] != 0U)
			{
				int py_base = FL_VP_Y + (gy * 8);
				int px_base = FL_VP_X + (gx * 8);
				unsigned char edge = 0U;
				if ((gx > 0 && s_solid[i00 - 1] == 0U) ||
					(gx + 1 < FL_W && s_solid[i00 + 1] == 0U) ||
					(gy > 0 && s_solid[i00 - FL_W] == 0U) ||
					(gy + 1 < FL_H && s_solid[i00 + FL_W] == 0U))
				{
					edge = 1U;
				}
				solid_col = (edge != 0U) ? 0xFF8CA0B4UL : 0xFF3C4858UL;
				for (sy = 0; sy < 8; sy++)
				{
					unsigned long *row = ctx->fb + ((unsigned long)(py_base + sy) * ctx->w) + (unsigned long)px_base;
					for (sx = 0; sx < 8; sx++) row[sx] = solid_col;
				}
				continue;
			}

			{
				float d00 = s_d[i00];
				float d10 = (s_solid[fidx(gx1, gy)] != 0U) ? d00 : s_d[fidx(gx1, gy)];
				float d01 = (s_solid[fidx(gx, gy1)] != 0U) ? d00 : s_d[fidx(gx, gy1)];
				float d11 = (s_solid[fidx(gx1, gy1)] != 0U) ? d00 : s_d[fidx(gx1, gy1)];
				/* Blend dye + velocity magnitude for crisp high-contrast vortex street */
				float vel = sqrtf((s_u[i00] * s_u[i00]) + (s_v[i00] * s_v[i00])) * 0.22f;
				float vals[4];
				vals[0] = (d00 * 1.15f) + vel;
				vals[1] = (0.5f * (d00 + d10) * 1.15f) + vel;
				vals[2] = (0.5f * (d00 + d01) * 1.15f) + vel;
				vals[3] = (0.25f * (d00 + d10 + d01 + d11) * 1.15f) + vel;

				for (sy = 0; sy < 2; sy++)
				{
					for (sx = 0; sx < 2; sx++)
					{
						float v = vals[(sy * 2) + sx];
						unsigned int lut_i;
						unsigned long col;
						int ry, py_base, px_base;
						if (v < 0.0f) v = 0.0f;
						if (v > 1.0f) v = 1.0f;
						lut_i = (unsigned int)(v * 255.0f);
						col = s_turbo[lut_i];
						py_base = FL_VP_Y + (gy * 8) + (sy * 4);
						px_base = FL_VP_X + (gx * 8) + (sx * 4);
						for (ry = 0; ry < 4; ry++)
						{
							unsigned long *row = ctx->fb + ((unsigned long)(py_base + ry) * ctx->w) + (unsigned long)px_base;
							row[0] = col; row[1] = col; row[2] = col; row[3] = col;
						}
					}
				}
			}
		}
	}
}

static void draw_kv(ppc_ui_ctx_t *ctx, signed long x, signed long y, signed long w,
	const char *k, const char *v, unsigned long col)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, col);
}

void PpcAppFluid_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	char buf[32];

	/* Handle finger stirring or obstacle painting */
	if (ctx->touch != 0)
	{
		if ((ctx->touch->down != 0U) &&
			(PpcUi_HitTest(ctx->touch, FL_VP_X, FL_VP_Y, FL_VP_W, FL_VP_H) != 0U))
		{
			int gx = (ctx->touch->x - FL_VP_X) / 8;
			int gy = (ctx->touch->y - FL_VP_Y) / 8;
			if (s_tool_wall != 0U)
			{
				add_disc_obstacle(gx, gy, 2);
			}
			else
			{
				float dx = (s_prev_down != 0U) ? ((float)(ctx->touch->x - s_prev_tx) * 0.25f) : 0.8f;
				float dy = (s_prev_down != 0U) ? ((float)(ctx->touch->y - s_prev_ty) * 0.25f) : 0.0f;
				int oy, ox;
				if (dx > 5.0f) dx = 5.0f; else if (dx < -5.0f) dx = -5.0f;
				if (dy > 5.0f) dy = 5.0f; else if (dy < -5.0f) dy = -5.0f;
				for (oy = -2; oy <= 2; oy++)
				{
					for (ox = -2; ox <= 2; ox++)
					{
						int tx = gx + ox, ty = gy + oy;
						if ((tx > 1) && (tx < FL_W - 2) && (ty > 1) && (ty < FL_H - 2))
						{
							int id = fidx(tx, ty);
							if (s_solid[id] == 0U)
							{
								s_u[id] += dx;
								s_v[id] += dy;
								s_d[id] = 1.0f;
							}
						}
					}
				}
			}
			s_prev_tx = ctx->touch->x;
			s_prev_ty = ctx->touch->y;
			s_prev_down = 1U;
		}
		else
		{
			s_prev_down = 0U;
		}
	}

	if (full_redraw != 0U)
	{
		int k;
		PpcUi_Card(ctx, 12, 64, 660, 526, "2D NAVIER-STOKES CFD (DRAG TO STIR / WALL)");
		PpcUi_DrawRect(ctx, FL_VP_X - 1, FL_VP_Y - 1, FL_VP_W + 2, FL_VP_H + 2, 1, PPC_COL_BORDER);
		/* Turbo colorbar strip beneath viewport */
		for (k = 0; k < 256; k++)
		{
			PpcUi_FillRect(ctx, FL_VP_X + 192 + k, FL_VP_Y + FL_VP_H + 10, 1, 10, s_turbo[k]);
		}
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, FL_VP_X + 150, FL_VP_Y + FL_VP_H + 11, "LOW", 1UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, FL_VP_X + 454, FL_VP_Y + FL_VP_H + 11, "HIGH", 1UL, PPC_COL_MUTED);

		PpcUi_Card(ctx, 682, 64, 330, 148, "CFD SCENARIO");
		if (PpcUi_Button(ctx, 694, 102, 98, 30, "TUNNEL",
			(s_preset == 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			apply_preset(0U);
		}
		if (PpcUi_Button(ctx, 798, 102, 98, 30, "DUAL",
			(s_preset == 1U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			apply_preset(1U);
		}
		if (PpcUi_Button(ctx, 902, 102, 98, 30, "TANK",
			(s_preset == 2U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			apply_preset(2U);
		}
		(void)PpcUi_Toggle(ctx, 694, 138, 150, 30, "TOOL: WALL", "TOOL: STIR", &s_tool_wall, PPC_COL_CYAN);
		if (PpcUi_Button(ctx, 850, 138, 150, 30, "CLEAR", PPC_COL_RED) != 0U)
		{
			apply_preset(s_preset);
		}
		PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 694, 174, 306, 26,
			"STABLE FLUIDS  VORTICITY + GS8", 1UL, PPC_COL_MUTED);

		PpcUi_Card(ctx, 682, 220, 330, 236, "FLUID PARAMS");
		snprintf(buf, sizeof(buf), "%.1f", s_vorticity);
		(void)PpcUi_Slider(ctx, 40, 696, 260, 302, 56, "VORTICITY", &s_vorticity, 0.0f, 14.0f, buf, PPC_COL_ORANGE);
		snprintf(buf, sizeof(buf), "%.1f", s_jet_speed);
		(void)PpcUi_Slider(ctx, 41, 696, 324, 302, 56, "JET SPEED", &s_jet_speed, 0.5f, 4.0f, buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%.3f", s_dissip);
		(void)PpcUi_Slider(ctx, 42, 696, 388, 302, 56, "DISSIP", &s_dissip, 0.960f, 0.998f, buf, PPC_COL_GREEN);

		PpcUi_Card(ctx, 682, 464, 330, 126, "CFD TELEMETRY");
		draw_kv(ctx, 696, 502, 302, "GRID", "80x56", PPC_COL_TEXT);
		snprintf(buf, sizeof(buf), "%.2f", s_max_vel);
		draw_kv(ctx, 696, 524, 302, "MAX VEL", buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%lu.%lu ms", s_solver_us / 1000UL, (s_solver_us % 1000UL) / 100UL);
		draw_kv(ctx, 696, 546, 302, "SOLVER", buf, PPC_COL_GREEN);
		draw_kv(ctx, 696, 568, 302, "TOOL", (s_tool_wall != 0U) ? "OBSTACLE" : "STIR+DYE", PPC_COL_ORANGE);
	}
	else
	{
		unsigned long vw;
		PpcUi_FillRect(ctx, 820, 520, 182, 64, PPC_COL_SURFACE);
		snprintf(buf, sizeof(buf), "%.2f", s_max_vel);
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 524, buf, 2UL, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%lu.%lu ms", s_solver_us / 1000UL, (s_solver_us % 1000UL) / 100UL);
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 546, buf, 2UL, PPC_COL_GREEN);
		buf[0] = 0;
		{
			const char *tl = (s_tool_wall != 0U) ? "OBSTACLE" : "STIR+DYE";
			vw = PpcUiFont_MeasureWidth(tl, 2UL);
			PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 568, tl, 2UL, PPC_COL_ORANGE);
		}
		PpcHalDisp_AddDirtyRect(FL_VP_X, FL_VP_Y, FL_VP_W, FL_VP_H);
		PpcHalDisp_AddDirtyRect(820, 520, 182, 64);
	}

	render_fluid_viewport(ctx);
}

void PpcAppFluid_PublishTelemetry(void)
{
	gPpcUi.FluidMaxVel = s_max_vel;
}
