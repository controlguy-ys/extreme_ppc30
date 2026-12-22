#include <math.h>
#include <stdio.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcUiCore.h"
#include "PpcUiFont.h"
#include "PpcUiWidgets.h"
#include "PpcAppCtrlLab.h"

#ifndef PPC_PI_F
#define PPC_PI_F 3.14159265358979323846f
#endif

#define RAD2DEG_F (180.0f / PPC_PI_F)

enum
{
	CTRL_ARENA_X = 24,
	CTRL_ARENA_Y = 104,
	CTRL_ARENA_W = 636,
	CTRL_ARENA_H = 330,
	CTRL_PHASE_LEN = 128,
	CTRL_TRAIL_LEN = 48
};

/* Plant parameters */
#define D_M   1.0f
#define D_m1  0.25f
#define D_m2  0.20f
#define D_L1  0.55f
#define D_L2  0.50f
#define P_G   9.81f

#define S_M   1.0f
#define S_m   0.25f
#define S_L   0.60f

static unsigned short s_plant_mode = 0U; /* 0=DOUBLE, 1=SINGLE */
static unsigned char s_ctrl_on = 1U;
static unsigned char s_auto_kick = 1U;
static unsigned char s_locked = 1U;
static unsigned char s_swinging = 0U;

static float s_lqr_gain = 1.00f;
static float s_x_ref = 0.0f;
static float s_kick_mag = 0.45f; /* rad/s for DOUBLE (scaled x2.4 for SINGLE) */
static float s_force_u = 0.0f;

/* Double state: [x, th1, th2, xd, w1, w2] */
static float s_d[6];
/* Single state: [x, xd, th, w] */
static float s_s[4];

static float s_phase_th[CTRL_PHASE_LEN];
static float s_phase_w[CTRL_PHASE_LEN];
static unsigned int s_phase_head = 0U;

static float s_tip_x[CTRL_TRAIL_LEN];
static float s_tip_y[CTRL_TRAIL_LEN];
static unsigned int s_tip_head = 0U;

static float s_auto_timer = 0.0f;
static float s_auto_sign = 1.0f;
static float s_fallen_timer = 0.0f;
static float s_kick_flash = 0.0f;
static float s_kick_x = 0.0f;
static float s_kick_y = 0.0f;
static unsigned long s_step_div = 0UL;

static float wrap_pi(float a)
{
	while (a > PPC_PI_F) a -= (2.0f * PPC_PI_F);
	while (a < -PPC_PI_F) a += (2.0f * PPC_PI_F);
	return a;
}

static int solve_3x3(float A[3][3], float b[3], float x[3])
{
	float det;
	float m00 = (A[1][1] * A[2][2]) - (A[1][2] * A[2][1]);
	float m01 = (A[1][0] * A[2][2]) - (A[1][2] * A[2][0]);
	float m02 = (A[1][0] * A[2][1]) - (A[1][1] * A[2][0]);
	float inv;

	det = (A[0][0] * m00) - (A[0][1] * m01) + (A[0][2] * m02);
	if (fabsf(det) < 1.0e-6f)
	{
		return 0;
	}
	inv = 1.0f / det;

	x[0] = ((b[0] * m00) -
			(A[0][1] * ((b[1] * A[2][2]) - (A[1][2] * b[2]))) +
			(A[0][2] * ((b[1] * A[2][1]) - (A[1][1] * b[2])))) * inv;
	x[1] = ((A[0][0] * ((b[1] * A[2][2]) - (A[1][2] * b[2]))) -
			(b[0] * m01) +
			(A[0][2] * ((A[1][0] * b[2]) - (b[1] * A[2][0])))) * inv;
	x[2] = ((A[0][0] * ((A[1][1] * b[2]) - (b[1] * A[2][1]))) -
			(A[0][1] * ((A[1][0] * b[2]) - (b[1] * A[2][0]))) +
			(b[0] * m02)) * inv;
	return 1;
}

static void double_deriv(const float st[6], float u, float dst[6])
{
	float th1 = st[1];
	float th2 = st[2];
	float xd = st[3];
	float w1 = st[4];
	float w2 = st[5];
	float c1 = cosf(th1), s1 = sinf(th1);
	float c2 = cosf(th2), s2 = sinf(th2);
	float c12 = cosf(th1 - th2), s12 = sinf(th1 - th2);
	float A[3][3];
	float b[3];
	float acc[3] = { 0.0f, 0.0f, 0.0f };
	float damp_p = (s_locked != 0U) ? 0.02f : 0.14f;

	A[0][0] = D_M + D_m1 + D_m2;
	A[0][1] = (D_m1 + D_m2) * D_L1 * c1;
	A[0][2] = D_m2 * D_L2 * c2;
	A[1][0] = A[0][1];
	A[1][1] = (D_m1 + D_m2) * D_L1 * D_L1;
	A[1][2] = D_m2 * D_L1 * D_L2 * c12;
	A[2][0] = A[0][2];
	A[2][1] = A[1][2];
	A[2][2] = D_m2 * D_L2 * D_L2;

	b[0] = u - (0.10f * xd) + ((D_m1 + D_m2) * D_L1 * s1 * w1 * w1) + (D_m2 * D_L2 * s2 * w2 * w2);
	b[1] = ((D_m1 + D_m2) * P_G * D_L1 * s1) - (D_m2 * D_L1 * D_L2 * s12 * w2 * w2) - (damp_p * w1);
	b[2] = (D_m2 * P_G * D_L2 * s2) + (D_m2 * D_L1 * D_L2 * s12 * w1 * w1) - (damp_p * w2);

	(void)solve_3x3(A, b, acc);
	dst[0] = xd;
	dst[1] = w1;
	dst[2] = w2;
	dst[3] = acc[0];
	dst[4] = acc[1];
	dst[5] = acc[2];
}

static void single_deriv(const float st[4], float u, float dst[4])
{
	float xd = st[1];
	float th = st[2];
	float w = st[3];
	float ct = cosf(th);
	float sn = sinf(th);
	float denom = S_M + (S_m * sn * sn);
	float th_dd = (((S_M + S_m) * P_G * sn) - (ct * (u - (0.10f * xd) + (S_m * S_L * w * w * sn)))) /
		(S_L * denom) - (0.02f * w);
	float x_dd = (u - (0.10f * xd) + (S_m * S_L * w * w * sn) - (S_m * S_L * ct * th_dd)) / (S_M + S_m);

	dst[0] = xd;
	dst[1] = x_dd;
	dst[2] = w;
	dst[3] = th_dd;
}

static void get_bob_world(float *x_out, float *y_out)
{
	if (s_plant_mode == 0U)
	{
		*x_out = s_d[0] + (D_L1 * sinf(s_d[1])) + (D_L2 * sinf(s_d[2]));
		*y_out = (D_L1 * cosf(s_d[1])) + (D_L2 * cosf(s_d[2]));
	}
	else
	{
		*x_out = s_s[0] + (S_L * sinf(s_s[2]));
		*y_out = S_L * cosf(s_s[2]);
	}
}

static void apply_kick(float dir_sign)
{
	if (s_plant_mode == 0U)
	{
		s_d[4] += dir_sign * s_kick_mag;
		s_d[5] -= dir_sign * s_kick_mag * 0.45f;
	}
	else
	{
		s_s[3] += dir_sign * (s_kick_mag * 2.4f);
	}
	get_bob_world(&s_kick_x, &s_kick_y);
	s_kick_flash = 1.0f;
}

static void reset_plant(unsigned char drop_for_swing)
{
	unsigned int i;
	s_d[0] = s_x_ref * 0.2f;
	s_d[1] = 0.08f;
	s_d[2] = -0.05f;
	s_d[3] = 0.0f;
	s_d[4] = 0.35f;
	s_d[5] = -0.20f;

	s_s[0] = 0.0f;
	s_s[1] = 0.0f;
	s_s[2] = (drop_for_swing != 0U) ? (PPC_PI_F - 0.05f) : 0.08f;
	s_s[3] = (drop_for_swing != 0U) ? 0.0f : 0.4f;

	s_force_u = 0.0f;
	s_fallen_timer = 0.0f;
	s_auto_timer = 0.0f;
	s_locked = (drop_for_swing != 0U && s_plant_mode == 1U) ? 0U : 1U;
	s_swinging = (drop_for_swing != 0U && s_plant_mode == 1U) ? 1U : 0U;

	memset(s_phase_th, 0, sizeof(s_phase_th));
	memset(s_phase_w, 0, sizeof(s_phase_w));
	s_phase_head = 0U;

	{
		float bx, by;
		get_bob_world(&bx, &by);
		for (i = 0U; i < CTRL_TRAIL_LEN; i++)
		{
			s_tip_x[i] = bx;
			s_tip_y[i] = by;
		}
	}
	s_tip_head = 0U;
}

void PpcAppCtrlLab_Init(void)
{
	s_plant_mode = 0U;
	s_ctrl_on = 1U;
	s_auto_kick = 1U;
	s_lqr_gain = 1.00f;
	s_x_ref = 0.0f;
	s_kick_mag = 0.45f;
	s_auto_sign = 1.0f;
	s_kick_flash = 0.0f;
	s_step_div = 0UL;
	reset_plant(0U);
}

void PpcAppCtrlLab_Step(float dt)
{
	/* Fixed 500 Hz RK4 integration (5 substeps per 10 ms tick) */
	static const float K2[6] = { 8.6603f, -295.5485f, 413.6902f, 15.8284f, -10.8631f, 67.8805f };
	static const float K1[4] = { -6.3246f, -8.8429f, -65.3322f, -16.3963f };
	const float h = 0.002f;
	int sub;
	int i;

	(void)dt;
	s_step_div++;

	if (s_kick_flash > 0.0f)
	{
		s_kick_flash -= 0.025f;
		if (s_kick_flash < 0.0f) s_kick_flash = 0.0f;
	}

	if ((s_auto_kick != 0U) && (s_ctrl_on != 0U) && (s_locked != 0U))
	{
		s_auto_timer += 0.01f;
		if (s_auto_timer >= 3.5f)
		{
			s_auto_timer = 0.0f;
			apply_kick(s_auto_sign);
			s_auto_sign = -s_auto_sign;
		}
	}

	for (sub = 0; sub < 5; sub++)
	{
		if (s_plant_mode == 0U)
		{
			float k1[6], k2[6], k3[6], k4[6], tmp[6];
			float u = 0.0f;

			if ((fabsf(s_d[1]) > 0.85f) || (fabsf(s_d[2]) > 0.95f))
			{
				s_locked = 0U;
			}
			s_swinging = 0U;

			if ((s_ctrl_on != 0U) && (s_locked != 0U))
			{
				u = -s_lqr_gain * (
					(K2[0] * (s_d[0] - s_x_ref)) +
					(K2[1] * s_d[1]) +
					(K2[2] * s_d[2]) +
					(K2[3] * s_d[3]) +
					(K2[4] * s_d[4]) +
					(K2[5] * s_d[5]));
				if (u < -80.0f) u = -80.0f;
				if (u > 80.0f) u = 80.0f;
			}
			else if (s_locked == 0U)
			{
				u = -4.0f * s_d[0] - 3.0f * s_d[3];
			}
			s_force_u = u;

			double_deriv(s_d, u, k1);
			for (i = 0; i < 6; i++) tmp[i] = s_d[i] + (0.5f * h * k1[i]);
			double_deriv(tmp, u, k2);
			for (i = 0; i < 6; i++) tmp[i] = s_d[i] + (0.5f * h * k2[i]);
			double_deriv(tmp, u, k3);
			for (i = 0; i < 6; i++) tmp[i] = s_d[i] + (h * k3[i]);
			double_deriv(tmp, u, k4);
			for (i = 0; i < 6; i++)
			{
				s_d[i] += (h / 6.0f) * (k1[i] + (2.0f * k2[i]) + (2.0f * k3[i]) + k4[i]);
			}

			s_d[1] = wrap_pi(s_d[1]);
			s_d[2] = wrap_pi(s_d[2]);
			if (s_d[0] < -1.45f) { s_d[0] = -1.45f; if (s_d[3] < 0.0f) s_d[3] = -0.3f * s_d[3]; }
			if (s_d[0] >  1.45f) { s_d[0] =  1.45f; if (s_d[3] > 0.0f) s_d[3] = -0.3f * s_d[3]; }
		}
		else
		{
			float k1[4], k2[4], k3[4], k4[4], tmp[4];
			float u = 0.0f;
			float th = wrap_pi(s_s[2]);
			s_s[2] = th;

			if (s_ctrl_on != 0U)
			{
				if ((fabsf(th) < 0.42f) && (fabsf(s_s[3]) < 6.0f))
				{
					s_locked = 1U;
					s_swinging = 0U;
					u = -s_lqr_gain * (
						(K1[0] * (s_s[0] - s_x_ref)) +
						(K1[1] * s_s[1]) +
						(K1[2] * th) +
						(K1[3] * s_s[3]));
				}
				else
				{
					float E = (0.5f * S_m * S_L * S_L * s_s[3] * s_s[3]) +
						(S_m * P_G * S_L * (cosf(th) - 1.0f));
					s_locked = 0U;
					s_swinging = 1U;
					u = (32.0f * E * (((s_s[3] * cosf(th)) >= 0.0f) ? 1.0f : -1.0f)) -
						(3.0f * (s_s[0] - s_x_ref)) - (2.5f * s_s[1]);
					if ((fabsf(s_s[3]) < 0.15f) && (fabsf(fabsf(th) - PPC_PI_F) < 0.25f))
					{
						u = 16.0f;
					}
				}
				if (u < -45.0f) u = -45.0f;
				if (u > 45.0f) u = 45.0f;
			}
			else
			{
				s_locked = 0U;
				s_swinging = 0U;
			}
			s_force_u = u;

			single_deriv(s_s, u, k1);
			for (i = 0; i < 4; i++) tmp[i] = s_s[i] + (0.5f * h * k1[i]);
			single_deriv(tmp, u, k2);
			for (i = 0; i < 4; i++) tmp[i] = s_s[i] + (0.5f * h * k2[i]);
			single_deriv(tmp, u, k3);
			for (i = 0; i < 4; i++) tmp[i] = s_s[i] + (h * k3[i]);
			single_deriv(tmp, u, k4);
			for (i = 0; i < 4; i++)
			{
				s_s[i] += (h / 6.0f) * (k1[i] + (2.0f * k2[i]) + (2.0f * k3[i]) + k4[i]);
			}
			s_s[2] = wrap_pi(s_s[2]);
			if (s_s[0] < -1.45f) { s_s[0] = -1.45f; if (s_s[1] < 0.0f) s_s[1] = -0.3f * s_s[1]; }
			if (s_s[0] >  1.45f) { s_s[0] =  1.45f; if (s_s[1] > 0.0f) s_s[1] = -0.3f * s_s[1]; }
		}
	}

	/* Auto-recover DOUBLE after 2.0 s if fallen during auto demo */
	if ((s_plant_mode == 0U) && (s_locked == 0U) && (s_ctrl_on != 0U) && (s_auto_kick != 0U))
	{
		s_fallen_timer += 0.01f;
		if (s_fallen_timer >= 2.0f)
		{
			reset_plant(0U);
		}
	}
	else
	{
		s_fallen_timer = 0.0f;
	}

	/* Record phase portrait + tip trail at 50 Hz */
	if ((s_step_div & 1UL) == 0UL)
	{
		float bx, by;
		s_phase_th[s_phase_head] = (s_plant_mode == 0U) ? s_d[1] : s_s[2];
		s_phase_w[s_phase_head]  = (s_plant_mode == 0U) ? s_d[4] : s_s[3];
		s_phase_head = (s_phase_head + 1U) % CTRL_PHASE_LEN;

		get_bob_world(&bx, &by);
		s_tip_x[s_tip_head] = bx;
		s_tip_y[s_tip_head] = by;
		s_tip_head = (s_tip_head + 1U) % CTRL_TRAIL_LEN;
	}
}

static void draw_kv(ppc_ui_ctx_t *ctx, signed long x, signed long y, signed long w,
	const char *k, const char *v, unsigned long col)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, col);
}

void PpcAppCtrlLab_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	const signed long rail_y = 326;
	const signed long cx0 = CTRL_ARENA_X + (CTRL_ARENA_W / 2);
	const float ppm = 172.0f; /* pixels per meter */
	float cart_x = (s_plant_mode == 0U) ? s_d[0] : s_s[0];
	signed long cart_sx = cx0 + (signed long)(cart_x * ppm);
	signed long ref_sx = cx0 + (signed long)(s_x_ref * ppm);
	unsigned char rail_changed = 0U;
	unsigned long st_col;
	const char *st_txt;
	char buf[40];
	unsigned int i;

	/* Touch handling inside the physics arena */
	if (ctx->touch != 0)
	{
		if (PpcUi_HitTest(ctx->touch, CTRL_ARENA_X, CTRL_ARENA_Y, CTRL_ARENA_W, CTRL_ARENA_H) != 0U)
		{
			if ((ctx->touch->just_pressed != 0U) && (ctx->touch->y < 305))
			{
				float bx, by;
				signed long bob_sx;
				float dir;
				get_bob_world(&bx, &by);
				bob_sx = cx0 + (signed long)(bx * ppm);
				dir = (ctx->touch->x <= bob_sx) ? 1.0f : -1.0f;
				apply_kick(dir);
			}
			else if ((ctx->touch->down != 0U) && (ctx->touch->y >= 305))
			{
				float nx = (float)(ctx->touch->x - cx0) / ppm;
				if (nx < -1.0f) nx = -1.0f;
				if (nx > 1.0f) nx = 1.0f;
				if (fabsf(nx - s_x_ref) > 0.005f)
				{
					s_x_ref = nx;
					rail_changed = 1U;
				}
			}
		}
	}

	/* Main Arena Card */
	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 64, 660, 382, "INVERTED PENDULUM (TAP BOB TO KICK / DRAG RAIL)");
	}
	PpcUi_FillRect(ctx, CTRL_ARENA_X, CTRL_ARENA_Y, CTRL_ARENA_W, CTRL_ARENA_H, 0xFF0A0F15UL);
	PpcUi_DrawRect(ctx, CTRL_ARENA_X, CTRL_ARENA_Y, CTRL_ARENA_W, CTRL_ARENA_H, 1, PPC_COL_BORDER);
	if (full_redraw == 0U)
	{
		PpcHalDisp_AddDirtyRect(CTRL_ARENA_X, CTRL_ARENA_Y, CTRL_ARENA_W, CTRL_ARENA_H);
	}

	/* Background subtle grid */
	for (i = 1U; i < 6U; i++)
	{
		signed long gx = CTRL_ARENA_X + ((CTRL_ARENA_W * (signed long)i) / 6);
		PpcUi_FillRect(ctx, gx, CTRL_ARENA_Y + 1, 1, CTRL_ARENA_H - 2, 0xFF131B25UL);
	}
	for (i = 1U; i < 4U; i++)
	{
		signed long gy = CTRL_ARENA_Y + ((CTRL_ARENA_H * (signed long)i) / 4);
		PpcUi_FillRect(ctx, CTRL_ARENA_X + 1, gy, CTRL_ARENA_W - 2, 1, 0xFF131B25UL);
	}

	/* Track rail + end stops */
	PpcUi_FillRect(ctx, CTRL_ARENA_X + 26, rail_y - 2, CTRL_ARENA_W - 52, 5, PPC_COL_BORDER_HI);
	PpcUi_FillRect(ctx, cx0 - (signed long)(1.45f * ppm) - 6, rail_y - 18, 6, 36, PPC_COL_ORANGE);
	PpcUi_FillRect(ctx, cx0 + (signed long)(1.45f * ppm), rail_y - 18, 6, 36, PPC_COL_ORANGE);

	/* Setpoint chevron */
	PpcUi_FillRect(ctx, ref_sx - 1, rail_y - 26, 2, 48, PPC_COL_CYAN);
	PpcUi_DrawLineThick(ctx, ref_sx - 9, rail_y + 28, ref_sx, rail_y + 18, 2, PPC_COL_CYAN);
	PpcUi_DrawLineThick(ctx, ref_sx + 9, rail_y + 28, ref_sx, rail_y + 18, 2, PPC_COL_CYAN);

	/* Mode pill inside arena top-left */
	if (s_ctrl_on == 0U)
	{
		st_col = PPC_COL_MUTED; st_txt = "OPEN LOOP";
	}
	else if (s_locked != 0U)
	{
		st_col = PPC_COL_GREEN; st_txt = "LQR LOCK";
	}
	else if (s_swinging != 0U)
	{
		st_col = PPC_COL_YELLOW; st_txt = "SWING-UP";
	}
	else
	{
		st_col = PPC_COL_RED; st_txt = "FALLEN";
	}
	PpcUi_FillRoundRect(ctx, CTRL_ARENA_X + 12, CTRL_ARENA_Y + 12, 140, 30, 6, PPC_COL_SURFACE2);
	PpcUi_DrawRoundRect(ctx, CTRL_ARENA_X + 12, CTRL_ARENA_Y + 12, 140, 30, 6, st_col);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h,
		CTRL_ARENA_X + 12, CTRL_ARENA_Y + 12, 140, 30, st_txt, 2UL, st_col);

	/* Tip trail */
	for (i = 1U; i < CTRL_TRAIL_LEN; i++)
	{
		unsigned int i0 = (s_tip_head + i - 1U) % CTRL_TRAIL_LEN;
		unsigned int i1 = (s_tip_head + i) % CTRL_TRAIL_LEN;
		signed long x0 = cx0 + (signed long)(s_tip_x[i0] * ppm);
		signed long y0 = rail_y - 18 - (signed long)(s_tip_y[i0] * ppm);
		signed long x1 = cx0 + (signed long)(s_tip_x[i1] * ppm);
		signed long y1 = rail_y - 18 - (signed long)(s_tip_y[i1] * ppm);
		unsigned long tc = (i > (CTRL_TRAIL_LEN - 16U)) ? PPC_COL_CYAN : 0xFF1A4054UL;
		if ((x0 > CTRL_ARENA_X) && (x0 < (CTRL_ARENA_X + CTRL_ARENA_W)) &&
			(y0 > CTRL_ARENA_Y) && (y0 < (CTRL_ARENA_Y + CTRL_ARENA_H)) &&
			(x1 > CTRL_ARENA_X) && (x1 < (CTRL_ARENA_X + CTRL_ARENA_W)) &&
			(y1 > CTRL_ARENA_Y) && (y1 < (CTRL_ARENA_Y + CTRL_ARENA_H)))
		{
			PpcUi_DrawLine(ctx, x0, y0, x1, y1, tc);
		}
	}

	/* Servo cart + wheels */
	PpcUi_FillRoundRect(ctx, cart_sx - 34, rail_y - 22, 68, 30, 6, PPC_COL_ORANGE);
	PpcUi_DrawRoundRect(ctx, cart_sx - 34, rail_y - 22, 68, 30, 6, PPC_COL_WHITE);
	PpcUi_FillCircle(ctx, cart_sx - 20, rail_y + 10, 7, 0xFF4A5A6AUL);
	PpcUi_FillCircle(ctx, cart_sx + 20, rail_y + 10, 7, 0xFF4A5A6AUL);

	/* Live force vector arrow on cart */
	{
		signed long flen = (signed long)(s_force_u * 1.15f);
		if (flen > 90) flen = 90;
		if (flen < -90) flen = -90;
		if (flen > 4 || flen < -4)
		{
			unsigned long fc = (flen > 0) ? PPC_COL_GREEN : PPC_COL_RED;
			signed long fx1 = cart_sx + flen;
			signed long fy = rail_y - 7;
			PpcUi_DrawLineThick(ctx, cart_sx, fy, fx1, fy, 4, fc);
			PpcUi_FillCircle(ctx, fx1, fy, 4, fc);
		}
	}

	/* Pendulum links & bobs */
	{
		signed long px0 = cart_sx;
		signed long py0 = rail_y - 18;
		if (s_plant_mode == 0U)
		{
			signed long px1 = px0 + (signed long)(D_L1 * sinf(s_d[1]) * ppm);
			signed long py1 = py0 - (signed long)(D_L1 * cosf(s_d[1]) * ppm);
			signed long px2 = px1 + (signed long)(D_L2 * sinf(s_d[2]) * ppm);
			signed long py2 = py1 - (signed long)(D_L2 * cosf(s_d[2]) * ppm);
			PpcUi_DrawLineThick(ctx, px0, py0, px1, py1, 7, PPC_COL_CYAN);
			PpcUi_DrawLineThick(ctx, px1, py1, px2, py2, 6, PPC_COL_WHITE);
			PpcUi_FillCircle(ctx, px0, py0, 6, PPC_COL_WHITE);
			PpcUi_FillCircle(ctx, px1, py1, 12, PPC_COL_CYAN);
			PpcUi_DrawCircle(ctx, px1, py1, 12, PPC_COL_WHITE);
			PpcUi_FillCircle(ctx, px2, py2, 11, PPC_COL_YELLOW);
			PpcUi_DrawCircle(ctx, px2, py2, 11, PPC_COL_WHITE);
		}
		else
		{
			signed long px1 = px0 + (signed long)(S_L * sinf(s_s[2]) * ppm * 1.45f);
			signed long py1 = py0 - (signed long)(S_L * cosf(s_s[2]) * ppm * 1.45f);
			PpcUi_DrawLineThick(ctx, px0, py0, px1, py1, 7, PPC_COL_CYAN);
			PpcUi_FillCircle(ctx, px0, py0, 6, PPC_COL_WHITE);
			PpcUi_FillCircle(ctx, px1, py1, 14, PPC_COL_YELLOW);
			PpcUi_DrawCircle(ctx, px1, py1, 14, PPC_COL_WHITE);
		}
	}

	/* Kick shockwave ring */
	if (s_kick_flash > 0.05f)
	{
		signed long kx = cx0 + (signed long)(s_kick_x * ppm);
		signed long ky = rail_y - 18 - (signed long)(s_kick_y * ppm);
		signed long kr = 12 + (signed long)((1.0f - s_kick_flash) * 44.0f);
		PpcUi_DrawCircle(ctx, kx, ky, kr, PPC_COL_ORANGE);
		PpcUi_DrawCircle(ctx, kx, ky, kr + 1, PPC_COL_ORANGE);
	}

	/* Bottom-Left Card: Phase Portrait & Force Bar */
	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 454, 660, 136, "PHASE PORTRAIT & CONTROL EFFORT");
	}
	else
	{
		PpcUi_FillRect(ctx, 336, 492, 326, 88, PPC_COL_SURFACE);
		PpcHalDisp_AddDirtyRect(24, 492, 638, 88);
	}
	{
		const signed long phx = 24;
		const signed long phy = 492;
		const signed long phw = 300;
		const signed long phh = 88;
		const signed long pcx = phx + (phw / 2);
		const signed long pcy = phy + (phh / 2);
		float th_scale = (s_plant_mode == 0U) ? 360.0f : 140.0f;
		float w_scale = (s_plant_mode == 0U) ? 24.0f : 12.0f;

		PpcUi_FillRect(ctx, phx, phy, phw, phh, PPC_COL_BG);
		PpcUi_DrawRect(ctx, phx, phy, phw, phh, 1, PPC_COL_BORDER);
		PpcUi_FillRect(ctx, phx + 1, pcy, phw - 2, 1, 0xFF233040UL);
		PpcUi_FillRect(ctx, pcx, phy + 1, 1, phh - 2, 0xFF233040UL);

		for (i = 1U; i < CTRL_PHASE_LEN; i++)
		{
			unsigned int i0 = (s_phase_head + i - 1U) % CTRL_PHASE_LEN;
			unsigned int i1 = (s_phase_head + i) % CTRL_PHASE_LEN;
			signed long x0 = pcx + (signed long)(s_phase_th[i0] * th_scale);
			signed long y0 = pcy - (signed long)(s_phase_w[i0] * w_scale);
			signed long x1 = pcx + (signed long)(s_phase_th[i1] * th_scale);
			signed long y1 = pcy - (signed long)(s_phase_w[i1] * w_scale);
			unsigned long pc = (i > (CTRL_PHASE_LEN - 24U)) ? PPC_COL_GREEN : 0xFF1E4C3EUL;
			if ((x0 > phx) && (x0 < (phx + phw)) && (y0 > phy) && (y0 < (phy + phh)) &&
				(x1 > phx) && (x1 < (phx + phw)) && (y1 > phy) && (y1 < (phy + phh)))
			{
				PpcUi_DrawLine(ctx, x0, y0, x1, y1, pc);
			}
		}
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, phx + 6, phy + 4, "TH vs OMEGA", 1UL, PPC_COL_MUTED);
	}

	/* Bipolar force bar + angle readouts */
	{
		const signed long fx = 340;
		const signed long fy = 498;
		const signed long fw = 318;
		float u_max = (s_plant_mode == 0U) ? 80.0f : 45.0f;
		float norm = s_force_u / u_max;
		signed long mid = fx + (fw / 2);
		signed long bw;

		if (norm < -1.0f) norm = -1.0f;
		if (norm > 1.0f) norm = 1.0f;
		bw = (signed long)(norm * (float)((fw / 2) - 4));

		snprintf(buf, sizeof(buf), "FORCE u = %+.1f N", s_force_u);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, fx, fy, buf, 2UL, PPC_COL_TEXT);
		PpcUi_FillRoundRect(ctx, fx, fy + 24, fw, 22, 4, PPC_COL_SURFACE2);
		PpcUi_DrawRoundRect(ctx, fx, fy + 24, fw, 22, 4, PPC_COL_BORDER);
		PpcUi_FillRect(ctx, mid, fy + 24, 2, 22, PPC_COL_WHITE);
		if (bw > 0)
		{
			PpcUi_FillRect(ctx, mid + 2, fy + 27, bw, 16, PPC_COL_GREEN);
		}
		else if (bw < 0)
		{
			PpcUi_FillRect(ctx, mid + bw, fy + 27, -bw, 16, PPC_COL_RED);
		}

		if (s_plant_mode == 0U)
		{
			snprintf(buf, sizeof(buf), "1:%+.1f 2:%+.1f X%+.2f",
				s_d[1] * RAD2DEG_F, s_d[2] * RAD2DEG_F, s_d[0]);
		}
		else
		{
			snprintf(buf, sizeof(buf), "TH %+.1f DEG  X %+.2f m",
				s_s[2] * RAD2DEG_F, s_s[0]);
		}
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, fx, fy + 58, buf, 2UL, PPC_COL_CYAN);
	}

	/* Right Column: Plant & Disturbance */
	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 682, 64, 330, 162, "PLANT & DISTURBANCE");
		if (PpcUi_Button(ctx, 694, 108, 150, 32, "DOUBLE",
			(s_plant_mode == 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_plant_mode = 0U;
			s_kick_mag = 0.45f;
			reset_plant(0U);
		}
		if (PpcUi_Button(ctx, 850, 108, 150, 32, "SINGLE",
			(s_plant_mode == 1U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_plant_mode = 1U;
			s_kick_mag = 0.55f;
			reset_plant(1U);
		}
		(void)PpcUi_Toggle(ctx, 694, 146, 150, 32, "CTRL: ON", "CTRL: OFF", &s_ctrl_on, PPC_COL_GREEN);
		if (PpcUi_Button(ctx, 850, 146, 150, 32,
			(s_plant_mode == 1U) ? "SWING" : "RESET", PPC_COL_CYAN) != 0U)
		{
			reset_plant((s_plant_mode == 1U) ? 1U : 0U);
		}
		if (PpcUi_Button(ctx, 694, 184, 96, 32, "KICK -", PPC_COL_RED) != 0U)
		{
			apply_kick(-1.0f);
		}
		if (PpcUi_Button(ctx, 798, 184, 96, 32, "KICK +", PPC_COL_RED) != 0U)
		{
			apply_kick(1.0f);
		}
		(void)PpcUi_Toggle(ctx, 902, 184, 98, 32, "AUTO", "MAN", &s_auto_kick, PPC_COL_YELLOW);

		/* Right Column: LQR Tuning */
		PpcUi_Card(ctx, 682, 234, 330, 222, "LQR TUNING");
		snprintf(buf, sizeof(buf), "%.2fx", s_lqr_gain);
		(void)PpcUi_Slider(ctx, 30, 696, 276, 302, 54, "LQR GAIN", &s_lqr_gain, 0.70f, 1.50f, buf, PPC_COL_GREEN);
		snprintf(buf, sizeof(buf), "%+.2f m", s_x_ref);
		(void)PpcUi_Slider(ctx, 31, 696, 336, 302, 54, "POS REF", &s_x_ref, -1.00f, 1.00f, buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%.2f", s_kick_mag);
		(void)PpcUi_Slider(ctx, 32, 696, 396, 302, 54, "KICK MAG", &s_kick_mag, 0.20f, 1.20f, buf, PPC_COL_ORANGE);

		/* Right Column: Telemetry */
		PpcUi_Card(ctx, 682, 464, 330, 126, "TELEMETRY");
		draw_kv(ctx, 696, 502, 302, "PLANT", (s_plant_mode == 0U) ? "DOUBLE PEND" : "CART-POLE", PPC_COL_TEXT);
		draw_kv(ctx, 696, 524, 302, "SOLVER", "RK4 500 Hz", PPC_COL_CYAN);
		draw_kv(ctx, 696, 546, 302, "STATE", st_txt, st_col);
		snprintf(buf, sizeof(buf), "%+.1f N", s_force_u);
		draw_kv(ctx, 696, 568, 302, "FORCE", buf, (fabsf(s_force_u) > 35.0f) ? PPC_COL_ORANGE : PPC_COL_GREEN);
	}
	else
	{
		unsigned long vw;
		if (rail_changed != 0U)
		{
			PpcUi_FillRect(ctx, 692, 334, 310, 58, PPC_COL_SURFACE);
			snprintf(buf, sizeof(buf), "%+.2f m", s_x_ref);
			(void)PpcUi_Slider(ctx, 31, 696, 336, 302, 54, "POS REF", &s_x_ref, -1.00f, 1.00f, buf, PPC_COL_CYAN);
			PpcHalDisp_AddDirtyRect(692, 334, 310, 58);
		}
		PpcUi_FillRect(ctx, 820, 542, 182, 44, PPC_COL_SURFACE);
		vw = PpcUiFont_MeasureWidth(st_txt, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 546, st_txt, 2UL, st_col);
		snprintf(buf, sizeof(buf), "%+.1f N", s_force_u);
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 568, buf, 2UL,
			(fabsf(s_force_u) > 35.0f) ? PPC_COL_ORANGE : PPC_COL_GREEN);
		PpcHalDisp_AddDirtyRect(820, 542, 182, 44);
	}
}

void PpcAppCtrlLab_PublishTelemetry(void)
{
	gPpcUi.CtrlPlantMode = s_plant_mode;
	gPpcUi.CtrlLocked = (s_locked != 0U) ? 1 : 0;
	gPpcUi.CtrlAngle1Deg = ((s_plant_mode == 0U) ? s_d[1] : s_s[2]) * RAD2DEG_F;
	gPpcUi.CtrlAngle2Deg = (s_plant_mode == 0U) ? (s_d[2] * RAD2DEG_F) : 0.0f;
	gPpcUi.CtrlCartX = (s_plant_mode == 0U) ? s_d[0] : s_s[0];
	gPpcUi.CtrlForceN = s_force_u;
}
