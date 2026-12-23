#include <math.h>
#include <stdio.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiFont.h"
#include "PpcUiWidgets.h"
#include "PpcAppTwin3D.h"

#ifndef PPC_PI_F
#define PPC_PI_F 3.14159265358979323846f
#endif

#define DEG2RAD_F (PPC_PI_F / 180.0f)
#define RAD2DEG_F (180.0f / PPC_PI_F)

enum
{
	TWIN_VP_X = 22,
	TWIN_VP_Y = 104,
	TWIN_VP_W = 640,
	TWIN_VP_H = 476,
	TWIN_TRAIL_LEN = 96,
	CNC_PATH_LEN = 48
};

#define ROBOT_H_BASE 0.55f
#define ROBOT_L1     1.05f
#define ROBOT_L2     0.90f
#define ROBOT_L_TOOL 0.22f

/* Modes: 0=ROBOT IK, 1=DUAL CELL, 2=CNC G-CODE, 3=ORBIT, 4=MANUAL */
enum
{
	TWIN_MODE_ROBOT = 0U,
	TWIN_MODE_DUAL  = 1U,
	TWIN_MODE_CNC   = 2U,
	TWIN_MODE_ORBIT = 3U,
	TWIN_MODE_MAN   = 4U
};

typedef struct
{
	float x;
	float y;
	float z;
} vec3_t;

typedef struct
{
	float m[4][4];
} mat4_t;

typedef struct
{
	vec3_t w;
	float sx;
	float sy;
	float vz;
	unsigned char valid;
} vproj_t;

static unsigned short s_zbuf[TWIN_VP_W * TWIN_VP_H] __attribute__((aligned(16)));
static unsigned short s_mode = TWIN_MODE_ROBOT;
static float s_joints[6];
static float s_joints_b[6];
static float s_cam_yaw = 42.0f;
static float s_cam_pitch = 22.0f;
static float s_cam_dist = 3.05f;
static float s_time = 0.0f;
static float s_tcp[3];
static float s_tcp_b[3];
static float s_target[3];
static float s_target_b[3];
static float s_trail[TWIN_TRAIL_LEN][3];
static unsigned int s_trail_head = 0U;
static float s_dual_dist_mm = 0.0f;

/* CNC G-Code state (embedded pocket + diamond + boss contour) */
static float s_cnc_pos[3] = { 0.0f, 0.0f, 0.12f };
static float s_cnc_seg_t = 0.0f;
static unsigned int s_cnc_seg = 0U;
static float s_cnc_hist[CNC_PATH_LEN][3];
static unsigned int s_cnc_hist_count = 0U;

static unsigned long s_step_div = 0UL;
static unsigned short s_tris_drawn = 0U;
static unsigned long s_render_us = 0UL;
static unsigned char s_dragging_cam = 0U;
static signed short s_drag_last_x = 0;
static signed short s_drag_last_y = 0;

static vec3_t s_cam_pos;
static vec3_t s_cam_right;
static vec3_t s_cam_up;
static vec3_t s_cam_fwd;
static vec3_t s_light_dir;

static const float s_cnc_wps[17][3] =
{
	/* Outer rectangular pocket */
	{ -0.45f, -0.35f, 0.00f },
	{  0.45f, -0.35f, 0.00f },
	{  0.45f,  0.35f, 0.00f },
	{ -0.45f,  0.35f, 0.00f },
	{ -0.45f, -0.35f, 0.00f },
	/* Lift + diamond pass */
	{  0.00f, -0.28f, 0.08f },
	{  0.32f,  0.00f, 0.02f },
	{  0.00f,  0.28f, 0.02f },
	{ -0.32f,  0.00f, 0.02f },
	{  0.00f, -0.28f, 0.02f },
	/* Central boss circle */
	{  0.16f,  0.00f, 0.05f },
	{  0.11f,  0.11f, 0.05f },
	{  0.00f,  0.16f, 0.05f },
	{ -0.11f,  0.11f, 0.05f },
	{ -0.16f,  0.00f, 0.05f },
	{  0.00f, -0.16f, 0.05f },
	{  0.16f,  0.00f, 0.05f }
};

static vec3_t v3_sub(vec3_t a, vec3_t b)
{
	vec3_t r;
	r.x = a.x - b.x; r.y = a.y - b.y; r.z = a.z - b.z;
	return r;
}

static vec3_t v3_cross(vec3_t a, vec3_t b)
{
	vec3_t r;
	r.x = a.y * b.z - a.z * b.y;
	r.y = a.z * b.x - a.x * b.z;
	r.z = a.x * b.y - a.y * b.x;
	return r;
}

static float v3_dot(vec3_t a, vec3_t b)
{
	return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}

static vec3_t v3_norm(vec3_t a)
{
	float len = sqrtf(v3_dot(a, a));
	vec3_t r = { 0.0f, 0.0f, 1.0f };
	if (len > 1.0e-6f)
	{
		float inv = 1.0f / len;
		r.x = a.x * inv; r.y = a.y * inv; r.z = a.z * inv;
	}
	return r;
}

static mat4_t m4_ident(void)
{
	mat4_t r;
	memset(&r, 0, sizeof(r));
	r.m[0][0] = 1.0f;
	r.m[1][1] = 1.0f;
	r.m[2][2] = 1.0f;
	r.m[3][3] = 1.0f;
	return r;
}

static mat4_t m4_mul(const mat4_t *a, const mat4_t *b)
{
	mat4_t r;
	int i, j, k;
	for (i = 0; i < 4; i++)
	{
		for (j = 0; j < 4; j++)
		{
			float sum = 0.0f;
			for (k = 0; k < 4; k++)
			{
				sum += a->m[i][k] * b->m[k][j];
			}
			r.m[i][j] = sum;
		}
	}
	return r;
}

static mat4_t m4_trans(float tx, float ty, float tz)
{
	mat4_t r = m4_ident();
	r.m[0][3] = tx;
	r.m[1][3] = ty;
	r.m[2][3] = tz;
	return r;
}

static mat4_t m4_rot_z(float rad)
{
	mat4_t r = m4_ident();
	float c = cosf(rad);
	float s = sinf(rad);
	r.m[0][0] = c;  r.m[0][1] = -s;
	r.m[1][0] = s;  r.m[1][1] = c;
	return r;
}

static mat4_t m4_rot_y(float rad)
{
	mat4_t r = m4_ident();
	float c = cosf(rad);
	float s = sinf(rad);
	r.m[0][0] = c;  r.m[0][2] = s;
	r.m[2][0] = -s; r.m[2][2] = c;
	return r;
}

static vec3_t m4_transform_pt(const mat4_t *m, float x, float y, float z)
{
	vec3_t r;
	r.x = m->m[0][0] * x + m->m[0][1] * y + m->m[0][2] * z + m->m[0][3];
	r.y = m->m[1][0] * x + m->m[1][1] * y + m->m[1][2] * z + m->m[1][3];
	r.z = m->m[2][0] * x + m->m[2][1] * y + m->m[2][2] * z + m->m[2][3];
	return r;
}

static void eval_ik_target(float t, float out[3])
{
	out[0] = 1.05f + 0.35f * cosf(t);
	out[1] = 0.65f * sinf(t);
	out[2] = 0.75f + 0.35f * sinf(2.0f * t);
}

static void solve_ik_generic(const float local_tgt[3], float t_anim, float l1, float l2, float h_base, float j_out[6])
{
	float tx = local_tgt[0];
	float ty = local_tgt[1];
	float tz = local_tgt[2];
	float q1 = atan2f(ty, tx);
	float wc_r = sqrtf((tx * tx) + (ty * ty));
	float dz = (tz + ROBOT_L_TOOL) - h_base;
	float d = sqrtf((wc_r * wc_r) + (dz * dz));
	float d_max = l1 + l2 - 0.05f;
	float cos_q3, q3, phi, alpha, q2, q5;

	if (d < 0.32f) d = 0.32f;
	if (d > d_max) d = d_max;

	cos_q3 = ((d * d) - (l1 * l1) - (l2 * l2)) / (2.0f * l1 * l2);
	if (cos_q3 < -1.0f) cos_q3 = -1.0f;
	if (cos_q3 > 1.0f) cos_q3 = 1.0f;

	q3 = acosf(cos_q3);
	phi = atan2f(wc_r, dz);
	alpha = atan2f(l2 * sinf(q3), l1 + (l2 * cosf(q3)));
	q2 = phi - alpha;
	q5 = PPC_PI_F - (q2 + q3);

	j_out[0] = q1 * RAD2DEG_F;
	j_out[1] = q2 * RAD2DEG_F;
	j_out[2] = q3 * RAD2DEG_F;
	j_out[3] = 20.0f * sinf(t_anim * 0.7f);
	j_out[4] = q5 * RAD2DEG_F;
	j_out[5] = t_anim * 55.0f;
}

static void compute_fk_generic(const float j[6], float bx, float l1, float l2, float h_base,
	mat4_t *m0, mat4_t *m1, mat4_t *m2, mat4_t *m3, mat4_t *m4, mat4_t *m5, mat4_t *m6, float tcp_out[3])
{
	mat4_t t_root = m4_trans(bx, 0.0f, 0.0f);
	mat4_t t_base = m4_trans(0.0f, 0.0f, h_base);
	mat4_t rz1 = m4_rot_z(j[0] * DEG2RAD_F);
	mat4_t ry2 = m4_rot_y(j[1] * DEG2RAD_F);
	mat4_t t_l1 = m4_trans(0.0f, 0.0f, l1);
	mat4_t ry3 = m4_rot_y(j[2] * DEG2RAD_F);
	mat4_t t_l2 = m4_trans(0.0f, 0.0f, l2);
	mat4_t rz4 = m4_rot_z(j[3] * DEG2RAD_F);
	mat4_t ry5 = m4_rot_y(j[4] * DEG2RAD_F);
	mat4_t t_tool = m4_trans(0.0f, 0.0f, ROBOT_L_TOOL);
	mat4_t rz6 = m4_rot_z(j[5] * DEG2RAD_F);
	mat4_t tmp;

	*m0 = t_root;
	tmp = m4_mul(m0, &t_base);
	*m1 = m4_mul(&tmp, &rz1);
	*m2 = m4_mul(m1, &ry2);
	tmp = m4_mul(m2, &t_l1);
	*m3 = m4_mul(&tmp, &ry3);
	tmp = m4_mul(m3, &t_l2);
	*m4 = m4_mul(&tmp, &rz4);
	*m5 = m4_mul(m4, &ry5);
	tmp = m4_mul(m5, &t_tool);
	*m6 = m4_mul(&tmp, &rz6);

	tcp_out[0] = m6->m[0][3];
	tcp_out[1] = m6->m[1][3];
	tcp_out[2] = m6->m[2][3];
}

static void update_camera(void)
{
	float yaw = s_cam_yaw * DEG2RAD_F;
	float pitch = s_cam_pitch * DEG2RAD_F;
	float cy = cosf(yaw);
	float sy = sinf(yaw);
	float cp = cosf(pitch);
	float sp = sinf(pitch);
	vec3_t tgt;
	vec3_t world_up = { 0.0f, 0.0f, 1.0f };

	if (s_mode == TWIN_MODE_DUAL)
	{
		tgt.x = 0.0f; tgt.y = 0.0f; tgt.z = 0.72f;
	}
	else if (s_mode == TWIN_MODE_CNC)
	{
		tgt.x = 0.0f; tgt.y = 0.0f; tgt.z = 0.56f;
	}
	else
	{
		tgt.x = 0.35f; tgt.y = 0.0f; tgt.z = 0.92f;
	}

	s_cam_pos.x = tgt.x + (s_cam_dist * cp * cy);
	s_cam_pos.y = tgt.y + (s_cam_dist * cp * sy);
	s_cam_pos.z = tgt.z + (s_cam_dist * sp);

	s_cam_fwd = v3_norm(v3_sub(tgt, s_cam_pos));
	s_cam_right = v3_norm(v3_cross(s_cam_fwd, world_up));
	s_cam_up = v3_cross(s_cam_right, s_cam_fwd);
}

static vproj_t project_pt(vec3_t p)
{
	const float fov = 580.0f;
	vec3_t d = v3_sub(p, s_cam_pos);
	float vx = v3_dot(d, s_cam_right);
	float vy = v3_dot(d, s_cam_up);
	float vz = v3_dot(d, s_cam_fwd);
	vproj_t out;

	out.w = p;
	out.vz = vz;
	if (vz <= 0.15f)
	{
		out.sx = 0.0f;
		out.sy = 0.0f;
		out.valid = 0U;
		return out;
	}
	out.sx = (float)TWIN_VP_X + ((float)TWIN_VP_W * 0.5f) + ((vx * fov) / vz);
	out.sy = (float)TWIN_VP_Y + ((float)TWIN_VP_H * 0.5f) - ((vy * fov) / vz);
	out.valid = 1U;
	return out;
}

static unsigned long shade_color(unsigned long base_col, float intensity)
{
	unsigned long r = (base_col >> 16) & 0xFFUL;
	unsigned long g = (base_col >> 8) & 0xFFUL;
	unsigned long b = base_col & 0xFFUL;

	if (intensity < 0.25f) intensity = 0.25f;
	if (intensity > 1.15f) intensity = 1.15f;

	r = (unsigned long)((float)r * intensity);
	g = (unsigned long)((float)g * intensity);
	b = (unsigned long)((float)b * intensity);
	if (r > 255UL) r = 255UL;
	if (g > 255UL) g = 255UL;
	if (b > 255UL) b = 255UL;
	return 0xFF000000UL | (r << 16) | (g << 8) | b;
}

static void draw_line_vp(ppc_ui_ctx_t *ctx, float x0, float y0, float x1, float y1, unsigned long col)
{
	signed long ix0 = (signed long)x0;
	signed long iy0 = (signed long)y0;
	signed long ix1 = (signed long)x1;
	signed long iy1 = (signed long)y1;
	signed long dx = (ix1 >= ix0) ? (ix1 - ix0) : (ix0 - ix1);
	signed long sx = (ix0 < ix1) ? 1 : -1;
	signed long dy = (iy1 >= iy0) ? (iy0 - iy1) : (iy1 - iy0);
	signed long sy = (iy0 < iy1) ? 1 : -1;
	signed long err = dx + dy;
	signed long guard = 0;

	while (guard++ < 1600)
	{
		if ((ix0 >= TWIN_VP_X) && (ix0 < (TWIN_VP_X + TWIN_VP_W)) &&
			(iy0 >= TWIN_VP_Y) && (iy0 < (TWIN_VP_Y + TWIN_VP_H)))
		{
			ctx->fb[((unsigned long)iy0 * ctx->w) + (unsigned long)ix0] = col;
		}
		if ((ix0 == ix1) && (iy0 == iy1)) break;
		{
			signed long e2 = err * 2;
			if (e2 >= dy) { err += dy; ix0 += sx; }
			if (e2 <= dx) { err += dx; iy0 += sy; }
		}
	}
}

static void draw_line_3d(ppc_ui_ctx_t *ctx, vec3_t a, vec3_t b, unsigned long col)
{
	vproj_t pa = project_pt(a);
	vproj_t pb = project_pt(b);
	if ((pa.valid != 0U) && (pb.valid != 0U))
	{
		draw_line_vp(ctx, pa.sx, pa.sy, pb.sx, pb.sy, col);
	}
}

/* Integer Q15 depth + ARM NEON 4-pixel SIMD triangle rasterizer */
static void draw_tri_zbuf(ppc_ui_ctx_t *ctx, const vproj_t *p0, const vproj_t *p1,
	const vproj_t *p2, unsigned long base_col)
{
	vec3_t n;
	vec3_t to_cam;
	float ndl;
	unsigned long shaded;
	long ix0, iy0, ix1, iy1, ix2, iy2;
	float z0, z1, z2;
	long area;
	long min_x, max_x, min_y, max_y;
	long a01, b01, a12, b12, a20, b20;
	long w0_row, w1_row, w2_row;
	long dz_dx, dz_dy, z_row;
	long py;

	if ((p0->valid == 0U) || (p1->valid == 0U) || (p2->valid == 0U))
	{
		return;
	}

	/* World-space backface cull + Lambert shading */
	n = v3_norm(v3_cross(v3_sub(p1->w, p0->w), v3_sub(p2->w, p0->w)));
	to_cam = v3_sub(s_cam_pos, p0->w);
	if (v3_dot(n, to_cam) <= 0.0f)
	{
		return;
	}

	ndl = v3_dot(n, s_light_dir);
	if (ndl < 0.0f) ndl = 0.0f;
	shaded = shade_color(base_col, 0.30f + (0.70f * ndl));

	ix0 = (long)(p0->sx + 0.5f); iy0 = (long)(p0->sy + 0.5f);
	ix1 = (long)(p1->sx + 0.5f); iy1 = (long)(p1->sy + 0.5f);
	ix2 = (long)(p2->sx + 0.5f); iy2 = (long)(p2->sy + 0.5f);

	/* Reject extreme off-screen vertices to prevent int32 overflow in edge math */
	if ((ix0 < -1024) || (ix0 > 2048) || (iy0 < -1024) || (iy0 > 2048) ||
		(ix1 < -1024) || (ix1 > 2048) || (iy1 < -1024) || (iy1 > 2048) ||
		(ix2 < -1024) || (ix2 > 2048) || (iy2 < -1024) || (iy2 > 2048))
	{
		return;
	}

	z0 = (p0->vz - 0.15f) * 3276.0f;
	z1 = (p1->vz - 0.15f) * 3276.0f;
	z2 = (p2->vz - 0.15f) * 3276.0f;
	if (z0 < 0.0f) z0 = 0.0f; else if (z0 > 32766.0f) z0 = 32766.0f;
	if (z1 < 0.0f) z1 = 0.0f; else if (z1 > 32766.0f) z1 = 32766.0f;
	if (z2 < 0.0f) z2 = 0.0f; else if (z2 > 32766.0f) z2 = 32766.0f;

	area = ((ix1 - ix0) * (iy2 - iy0)) - ((iy1 - iy0) * (ix2 - ix0));
	if (area < 0)
	{
		long tx = ix1, ty = iy1;
		float tz = z1;
		ix1 = ix2; iy1 = iy2; z1 = z2;
		ix2 = tx;  iy2 = ty;  z2 = tz;
		area = -area;
	}
	if (area < 1)
	{
		return;
	}

	min_x = (ix0 < ix1) ? ((ix0 < ix2) ? ix0 : ix2) : ((ix1 < ix2) ? ix1 : ix2);
	max_x = (ix0 > ix1) ? ((ix0 > ix2) ? ix0 : ix2) : ((ix1 > ix2) ? ix1 : ix2);
	min_y = (iy0 < iy1) ? ((iy0 < iy2) ? iy0 : iy2) : ((iy1 < iy2) ? iy1 : iy2);
	max_y = (iy0 > iy1) ? ((iy0 > iy2) ? iy0 : iy2) : ((iy1 > iy2) ? iy1 : iy2);

	if (min_x < TWIN_VP_X) min_x = TWIN_VP_X;
	if (max_x >= (TWIN_VP_X + TWIN_VP_W)) max_x = TWIN_VP_X + TWIN_VP_W - 1;
	if (min_y < TWIN_VP_Y) min_y = TWIN_VP_Y;
	if (max_y >= (TWIN_VP_Y + TWIN_VP_H)) max_y = TWIN_VP_Y + TWIN_VP_H - 1;
	if ((min_x > max_x) || (min_y > max_y))
	{
		return;
	}

	s_tris_drawn++;

	a01 = iy0 - iy1; b01 = ix1 - ix0;
	a12 = iy1 - iy2; b12 = ix2 - ix1;
	a20 = iy2 - iy0; b20 = ix0 - ix2;

	w0_row = (a12 * (min_x - ix1)) + (b12 * (min_y - iy1));
	w1_row = (a20 * (min_x - ix2)) + (b20 * (min_y - iy2));
	w2_row = (a01 * (min_x - ix0)) + (b01 * (min_y - iy0));

	/* Q15 fixed-point depth gradients (0..32766 << 15 fits safely in signed int32) */
	{
		float inv_a = 32768.0f / (float)area;
		dz_dx = (long)((((float)a12 * z0) + ((float)a20 * z1) + ((float)a01 * z2)) * inv_a);
		dz_dy = (long)((((float)b12 * z0) + ((float)b20 * z1) + ((float)b01 * z2)) * inv_a);
		z_row = (long)((((float)w0_row * z0) + ((float)w1_row * z1) + ((float)w2_row * z2)) * inv_a);
	}

#if defined(__ARM_NEON)
	{
		const int32x4_t zero_s = vdupq_n_s32(0);
		const int32x4_t step_a12 = { 0, (int32_t)a12, (int32_t)(a12 * 2), (int32_t)(a12 * 3) };
		const int32x4_t step_a20 = { 0, (int32_t)a20, (int32_t)(a20 * 2), (int32_t)(a20 * 3) };
		const int32x4_t step_a01 = { 0, (int32_t)a01, (int32_t)(a01 * 2), (int32_t)(a01 * 3) };
		const int32x4_t step_z   = { 0, (int32_t)dz_dx, (int32_t)(dz_dx * 2), (int32_t)(dz_dx * 3) };
		const uint32x4_t col_v   = vdupq_n_u32((uint32_t)shaded);

		for (py = min_y; py <= max_y; py++)
		{
			long w0 = w0_row;
			long w1 = w1_row;
			long w2 = w2_row;
			long zc = z_row;
			long px = min_x;
			unsigned short *zptr = s_zbuf + ((unsigned long)(py - TWIN_VP_Y) * (unsigned long)TWIN_VP_W) + (unsigned long)(min_x - TWIN_VP_X);
			unsigned long *fbptr = ctx->fb + ((unsigned long)py * ctx->w) + (unsigned long)min_x;

			while ((px + 3) <= max_x)
			{
				int32x4_t w0v = vaddq_s32(vdupq_n_s32((int32_t)w0), step_a12);
				int32x4_t w1v = vaddq_s32(vdupq_n_s32((int32_t)w1), step_a20);
				int32x4_t w2v = vaddq_s32(vdupq_n_s32((int32_t)w2), step_a01);
				uint32x4_t m_in = vandq_u32(
					vandq_u32(vcgeq_s32(w0v, zero_s), vcgeq_s32(w1v, zero_s)),
					vcgeq_s32(w2v, zero_s));
				uint16x4_t m_in16 = vmovn_u32(m_in);

				if (vget_lane_u64(vreinterpret_u64_u16(m_in16), 0) != 0ULL)
				{
					int32x4_t zv = vaddq_s32(vdupq_n_s32((int32_t)zc), step_z);
					uint16x4_t z16v = vqmovun_s32(vshrq_n_s32(zv, 15));
					uint16x4_t old_z = vld1_u16(zptr);
					uint32x4_t m_z32 = vcltq_u32(vmovl_u16(z16v), vmovl_u16(old_z));
					uint32x4_t m_wr32 = vandq_u32(m_in, m_z32);
					uint16x4_t m_wr16 = vmovn_u32(m_wr32);

					if (vget_lane_u64(vreinterpret_u64_u16(m_wr16), 0) != 0ULL)
					{
						uint32x4_t old_fb = vld1q_u32((const uint32_t *)fbptr);
						vst1_u16(zptr, vbsl_u16(m_wr16, z16v, old_z));
						vst1q_u32((uint32_t *)fbptr, vbslq_u32(m_wr32, col_v, old_fb));
					}
				}
				w0 += a12 * 4;
				w1 += a20 * 4;
				w2 += a01 * 4;
				zc += dz_dx * 4;
				px += 4;
				zptr += 4;
				fbptr += 4;
			}

			for (; px <= max_x; px++)
			{
				if ((w0 >= 0) && (w1 >= 0) && (w2 >= 0))
				{
					long zi = (zc < 0) ? 0 : (zc >> 15);
					unsigned short z16 = (zi > 65534) ? 65534U : (unsigned short)zi;
					if (z16 < *zptr)
					{
						*zptr = z16;
						*fbptr = shaded;
					}
				}
				w0 += a12; w1 += a20; w2 += a01; zc += dz_dx;
				zptr++; fbptr++;
			}

			w0_row += b12;
			w1_row += b20;
			w2_row += b01;
			z_row += dz_dy;
		}
	}
#else
	for (py = min_y; py <= max_y; py++)
	{
		long w0 = w0_row;
		long w1 = w1_row;
		long w2 = w2_row;
		long zc = z_row;
		long px;
		unsigned short *zptr = s_zbuf + ((unsigned long)(py - TWIN_VP_Y) * (unsigned long)TWIN_VP_W) + (unsigned long)(min_x - TWIN_VP_X);
		unsigned long *fbptr = ctx->fb + ((unsigned long)py * ctx->w) + (unsigned long)min_x;

		for (px = min_x; px <= max_x; px++)
		{
			if ((w0 >= 0) && (w1 >= 0) && (w2 >= 0))
			{
				long zi = (zc < 0) ? 0 : (zc >> 15);
				unsigned short z16 = (zi > 65534) ? 65534U : (unsigned short)zi;
				if (z16 < *zptr)
				{
					*zptr = z16;
					*fbptr = shaded;
				}
			}
			w0 += a12; w1 += a20; w2 += a01; zc += dz_dx;
			zptr++; fbptr++;
		}
		w0_row += b12;
		w1_row += b20;
		w2_row += b01;
		z_row += dz_dy;
	}
#endif
}

static void draw_box_3d(ppc_ui_ctx_t *ctx, const mat4_t *M,
	float sx, float sy, float sz, float cx, float cy, float cz, unsigned long col)
{
	float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
	vproj_t v[8];
	static const unsigned char faces[6][4] =
	{
		{ 4, 5, 6, 7 }, { 0, 3, 2, 1 },
		{ 1, 2, 6, 5 }, { 3, 0, 4, 7 },
		{ 2, 3, 7, 6 }, { 0, 1, 5, 4 }
	};
	unsigned int i;

	v[0] = project_pt(m4_transform_pt(M, cx - hx, cy - hy, cz - hz));
	v[1] = project_pt(m4_transform_pt(M, cx + hx, cy - hy, cz - hz));
	v[2] = project_pt(m4_transform_pt(M, cx + hx, cy + hy, cz - hz));
	v[3] = project_pt(m4_transform_pt(M, cx - hx, cy + hy, cz - hz));
	v[4] = project_pt(m4_transform_pt(M, cx - hx, cy - hy, cz + hz));
	v[5] = project_pt(m4_transform_pt(M, cx + hx, cy - hy, cz + hz));
	v[6] = project_pt(m4_transform_pt(M, cx + hx, cy + hy, cz + hz));
	v[7] = project_pt(m4_transform_pt(M, cx - hx, cy + hy, cz + hz));

	for (i = 0U; i < 6U; i++)
	{
		draw_tri_zbuf(ctx, &v[faces[i][0]], &v[faces[i][1]], &v[faces[i][2]], col);
		draw_tri_zbuf(ctx, &v[faces[i][0]], &v[faces[i][2]], &v[faces[i][3]], col);
	}
}

static void draw_robot_arm(ppc_ui_ctx_t *ctx, const mat4_t *m0, const mat4_t *m1,
	const mat4_t *m2, const mat4_t *m3, const mat4_t *m4, const mat4_t *m5, const mat4_t *m6,
	float l1, float l2, unsigned long primary_col, unsigned long tcp_col, float sc)
{
	const unsigned long col_gunmetal = 0xFF3C4858UL;
	const unsigned long col_titan    = 0xFF6F8094UL;

	draw_box_3d(ctx, m0, 0.56f * sc, 0.56f * sc, 0.14f, 0.0f, 0.0f, 0.07f, col_gunmetal);
	draw_box_3d(ctx, m0, 0.40f * sc, 0.40f * sc, 0.22f, 0.0f, 0.0f, 0.25f, col_titan);
	draw_box_3d(ctx, m1, 0.34f * sc, 0.32f * sc, 0.24f, 0.0f, 0.0f, -0.06f, primary_col);
	draw_box_3d(ctx, m1, 0.22f * sc, 0.40f * sc, 0.22f, 0.0f, 0.0f, 0.00f, col_gunmetal);
	draw_box_3d(ctx, m2, 0.16f * sc, 0.18f * sc, l1 * 0.92f, 0.0f, 0.0f, l1 * 0.5f, primary_col);
	draw_box_3d(ctx, m2, 0.20f * sc, 0.23f * sc, 0.14f, 0.0f, 0.0f, 0.22f * sc, col_titan);
	draw_box_3d(ctx, m3, 0.19f * sc, 0.32f * sc, 0.19f, 0.0f, 0.0f, 0.0f, col_gunmetal);
	draw_box_3d(ctx, m3, 0.13f * sc, 0.15f * sc, l2 * 0.90f, 0.0f, 0.0f, l2 * 0.46f, col_titan);
	draw_box_3d(ctx, m3, 0.15f * sc, 0.17f * sc, 0.16f, 0.0f, 0.0f, l2 * 0.20f, primary_col);
	draw_box_3d(ctx, m4, 0.15f * sc, 0.22f * sc, 0.14f, 0.0f, 0.0f, 0.0f, col_gunmetal);
	draw_box_3d(ctx, m5, 0.13f * sc, 0.13f * sc, 0.12f, 0.0f, 0.0f, 0.07f, primary_col);
	draw_box_3d(ctx, m6, 0.16f * sc, 0.06f, 0.05f, 0.0f, 0.0f, -0.07f, col_titan);
	draw_box_3d(ctx, m6, 0.03f, 0.04f, 0.11f, -0.06f * sc, 0.0f, -0.01f, col_gunmetal);
	draw_box_3d(ctx, m6, 0.03f, 0.04f, 0.11f,  0.06f * sc, 0.0f, -0.01f, col_gunmetal);
	draw_box_3d(ctx, m6, 0.06f, 0.06f, 0.06f, 0.0f, 0.0f, 0.0f, tcp_col);
}

static void draw_kv(ppc_ui_ctx_t *ctx, signed long x, signed long y, signed long w,
	const char *k, const char *v, unsigned long col)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, col);
}

void PpcAppTwin3D_Init(void)
{
	unsigned int i;
	mat4_t m0, m1, m2, m3, m4, m5, m6;

	s_mode = TWIN_MODE_ROBOT;
	s_cam_yaw = 42.0f;
	s_cam_pitch = 22.0f;
	s_cam_dist = 3.05f;
	s_time = 0.0f;
	s_step_div = 0UL;
	s_tris_drawn = 0U;
	s_render_us = 0UL;
	s_dragging_cam = 0U;
	s_trail_head = 0U;
	s_cnc_seg = 0U;
	s_cnc_seg_t = 0.0f;
	s_cnc_hist_count = 0U;
	s_dual_dist_mm = 0.0f;

	s_light_dir.x = 0.55f;
	s_light_dir.y = -0.45f;
	s_light_dir.z = 0.72f;
	s_light_dir = v3_norm(s_light_dir);

	for (i = 0U; i < TWIN_TRAIL_LEN; i++)
	{
		float ts = -((float)(TWIN_TRAIL_LEN - 1U - i) * 0.04f);
		eval_ik_target(ts, s_trail[i]);
	}

	eval_ik_target(0.0f, s_target);
	solve_ik_generic(s_target, 0.0f, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE, s_joints);
	compute_fk_generic(s_joints, 0.0f, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE,
		&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
	memset(s_zbuf, 0xFF, sizeof(s_zbuf));
}

void PpcAppTwin3D_Step(float dt)
{
	mat4_t m0, m1, m2, m3, m4, m5, m6;

	s_step_div++;
	s_time += dt * 1.15f;

	if ((s_mode == TWIN_MODE_ROBOT) || (s_mode == TWIN_MODE_ORBIT))
	{
		eval_ik_target(s_time, s_target);
		solve_ik_generic(s_target, s_time, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE, s_joints);
		if (s_mode == TWIN_MODE_ORBIT)
		{
			s_cam_yaw += 18.0f * dt;
			if (s_cam_yaw >= 360.0f) s_cam_yaw -= 360.0f;
		}
		compute_fk_generic(s_joints, 0.0f, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
	}
	else if (s_mode == TWIN_MODE_DUAL)
	{
		float local_a[3], local_b[3];
		float dx, dy, dz;
		/* Synchronized pick-and-place above shared central table */
		s_target[0] = -0.10f + 0.30f * cosf(s_time * 1.1f);
		s_target[1] =  0.42f * sinf(s_time * 1.1f);
		s_target[2] =  0.56f + 0.22f * sinf(s_time * 2.2f);
		s_target_b[0] =  0.10f + 0.30f * cosf((s_time * 1.1f) + PPC_PI_F);
		s_target_b[1] =  0.42f * sinf((s_time * 1.1f) + PPC_PI_F);
		s_target_b[2] =  0.56f + 0.22f * cosf(s_time * 2.2f);

		local_a[0] = s_target[0] + 0.65f; local_a[1] = s_target[1]; local_a[2] = s_target[2];
		local_b[0] = s_target_b[0] - 0.65f; local_b[1] = s_target_b[1]; local_b[2] = s_target_b[2];

		solve_ik_generic(local_a, s_time, 0.85f, 0.72f, 0.48f, s_joints);
		solve_ik_generic(local_b, s_time + 1.5f, 0.85f, 0.72f, 0.48f, s_joints_b);
		compute_fk_generic(s_joints, -0.65f, 0.85f, 0.72f, 0.48f,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
		compute_fk_generic(s_joints_b, 0.65f, 0.85f, 0.72f, 0.48f,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp_b);

		dx = s_tcp[0] - s_tcp_b[0];
		dy = s_tcp[1] - s_tcp_b[1];
		dz = s_tcp[2] - s_tcp_b[2];
		s_dual_dist_mm = sqrtf((dx * dx) + (dy * dy) + (dz * dz)) * 1000.0f;
	}
	else if (s_mode == TWIN_MODE_CNC)
	{
		unsigned int next_seg = (s_cnc_seg + 1U) % 17U;
		s_cnc_seg_t += dt * 1.4f;
		if (s_cnc_seg_t >= 1.0f)
		{
			s_cnc_seg_t -= 1.0f;
			s_cnc_seg = next_seg;
			next_seg = (s_cnc_seg + 1U) % 17U;
			if (s_cnc_seg == 0U)
			{
				s_cnc_hist_count = 0U;
			}
		}
		s_cnc_pos[0] = s_cnc_wps[s_cnc_seg][0] + s_cnc_seg_t * (s_cnc_wps[next_seg][0] - s_cnc_wps[s_cnc_seg][0]);
		s_cnc_pos[1] = s_cnc_wps[s_cnc_seg][1] + s_cnc_seg_t * (s_cnc_wps[next_seg][1] - s_cnc_wps[s_cnc_seg][1]);
		s_cnc_pos[2] = s_cnc_wps[s_cnc_seg][2] + s_cnc_seg_t * (s_cnc_wps[next_seg][2] - s_cnc_wps[s_cnc_seg][2]);
		s_tcp[0] = s_cnc_pos[0];
		s_tcp[1] = s_cnc_pos[1];
		s_tcp[2] = s_cnc_pos[2] + 0.34f;

		if ((s_step_div & 3UL) == 0UL)
		{
			if (s_cnc_hist_count < CNC_PATH_LEN)
			{
				s_cnc_hist[s_cnc_hist_count][0] = s_cnc_pos[0];
				s_cnc_hist[s_cnc_hist_count][1] = s_cnc_pos[1];
				s_cnc_hist[s_cnc_hist_count][2] = s_cnc_pos[2];
				s_cnc_hist_count++;
			}
		}
	}
	else
	{
		compute_fk_generic(s_joints, 0.0f, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
	}

	if ((s_step_div & 1UL) == 0UL)
	{
		s_trail[s_trail_head][0] = s_tcp[0];
		s_trail[s_trail_head][1] = s_tcp[1];
		s_trail[s_trail_head][2] = s_tcp[2];
		s_trail_head = (s_trail_head + 1U) % TWIN_TRAIL_LEN;
	}
}

static void render_cnc_scene(ppc_ui_ctx_t *ctx)
{
	mat4_t m_world = m4_ident();
	mat4_t m_table = m4_trans(-s_cnc_pos[0] * 0.45f, -s_cnc_pos[1] * 0.45f, 0.0f);
	mat4_t m_head  = m4_trans(s_cnc_pos[0] * 0.55f, s_cnc_pos[1] * 0.55f, s_cnc_pos[2]);
	float billet_top_z = 0.34f;
	unsigned int i;

	/* Cast-iron machine base + column */
	draw_box_3d(ctx, &m_world, 1.50f, 1.15f, 0.14f, 0.0f, 0.0f, 0.07f, 0xFF2E3845UL);
	draw_box_3d(ctx, &m_world, 0.36f, 0.42f, 1.25f, 0.0f, -0.58f, 0.68f, 0xFF3C4858UL);
	draw_box_3d(ctx, &m_world, 0.38f, 0.85f, 0.22f, 0.0f, -0.22f, 1.18f, 0xFF4A5A6AUL);

	/* Moving X/Y table + aluminum billet */
	draw_box_3d(ctx, &m_table, 1.15f, 0.90f, 0.08f, 0.0f, 0.0f, 0.18f, 0xFF566678UL);
	draw_box_3d(ctx, &m_table, 0.96f, 0.76f, 0.12f, 0.0f, 0.0f, 0.28f, 0xFF8CA0B4UL);

	/* Z-axis spindle head + orange shroud + spinning cyan endmill */
	draw_box_3d(ctx, &m_head, 0.28f, 0.28f, 0.38f, 0.0f, 0.0f, 0.80f, PPC_COL_ORANGE);
	draw_box_3d(ctx, &m_head, 0.16f, 0.16f, 0.18f, 0.0f, 0.0f, 0.56f, 0xFF6F8094UL);
	draw_box_3d(ctx, &m_head, 0.06f, 0.06f, 0.22f, 0.0f, 0.0f, 0.44f, PPC_COL_CYAN);

	/* Planned G-code wireframe + machined glowing path on billet */
	for (i = 1U; i < 17U; i++)
	{
		vec3_t a = { m_table.m[0][3] + s_cnc_wps[i - 1U][0], m_table.m[1][3] + s_cnc_wps[i - 1U][1], billet_top_z + s_cnc_wps[i - 1U][2] * 0.5f };
		vec3_t b = { m_table.m[0][3] + s_cnc_wps[i][0],      m_table.m[1][3] + s_cnc_wps[i][1],      billet_top_z + s_cnc_wps[i][2] * 0.5f };
		draw_line_3d(ctx, a, b, 0xFF284860UL);
	}
	for (i = 1U; i < s_cnc_hist_count; i++)
	{
		vec3_t a = { m_table.m[0][3] + s_cnc_hist[i - 1U][0], m_table.m[1][3] + s_cnc_hist[i - 1U][1], billet_top_z + 0.008f + s_cnc_hist[i - 1U][2] * 0.5f };
		vec3_t b = { m_table.m[0][3] + s_cnc_hist[i][0],      m_table.m[1][3] + s_cnc_hist[i][1],      billet_top_z + 0.008f + s_cnc_hist[i][2] * 0.5f };
		draw_line_3d(ctx, a, b, (i + 6U >= s_cnc_hist_count) ? PPC_COL_YELLOW : PPC_COL_CYAN);
	}
}

void PpcAppTwin3D_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	mat4_t m0, m1, m2, m3, m4, m5, m6;
	unsigned long t0 = PpcHalTouch_GetTicksUs();
	signed long i;
	char buf[40];

	if (ctx->touch != 0)
	{
		if ((ctx->touch->just_pressed != 0U) &&
			(PpcUi_HitTest(ctx->touch, TWIN_VP_X, TWIN_VP_Y, TWIN_VP_W, TWIN_VP_H) != 0U))
		{
			s_dragging_cam = 1U;
			s_drag_last_x = ctx->touch->x;
			s_drag_last_y = ctx->touch->y;
		}
		if (ctx->touch->down == 0U)
		{
			s_dragging_cam = 0U;
		}
		else if (s_dragging_cam != 0U)
		{
			signed long dx = ctx->touch->x - s_drag_last_x;
			signed long dy = ctx->touch->y - s_drag_last_y;
			s_drag_last_x = ctx->touch->x;
			s_drag_last_y = ctx->touch->y;
			s_cam_yaw -= (float)dx * 0.45f;
			s_cam_pitch += (float)dy * 0.35f;
			if (s_cam_pitch < 8.0f) s_cam_pitch = 8.0f;
			if (s_cam_pitch > 72.0f) s_cam_pitch = 72.0f;
		}
	}

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 64, 660, 526, "3D TWIN (NEON Q16 / DRAG TO ORBIT)");
	}
	PpcUi_FillRect(ctx, TWIN_VP_X, TWIN_VP_Y, TWIN_VP_W, TWIN_VP_H, 0xFF0A0F15UL);
	PpcUi_DrawRect(ctx, TWIN_VP_X, TWIN_VP_Y, TWIN_VP_W, TWIN_VP_H, 1, PPC_COL_BORDER);
	if (full_redraw == 0U)
	{
		PpcHalDisp_AddDirtyRect(TWIN_VP_X, TWIN_VP_Y, TWIN_VP_W, TWIN_VP_H);
	}

	memset(s_zbuf, 0xFF, sizeof(s_zbuf));
	s_tris_drawn = 0U;
	update_camera();

	/* Floor grid */
	for (i = -4; i <= 4; i++)
	{
		float c = (float)i * 0.45f;
		vec3_t a = { -1.8f, c, 0.0f }, b = { 1.8f, c, 0.0f };
		vec3_t d = { c, -1.8f, 0.0f }, e = { c, 1.8f, 0.0f };
		unsigned long gcol = (i == 0) ? 0xFF283648UL : 0xFF18222EUL;
		draw_line_3d(ctx, a, b, gcol);
		draw_line_3d(ctx, d, e, gcol);
	}
	{
		vec3_t o = { 0.0f, 0.0f, 0.005f };
		vec3_t ax = { 0.55f, 0.0f, 0.005f };
		vec3_t ay = { 0.0f, 0.55f, 0.005f };
		vec3_t az = { 0.0f, 0.0f, 0.55f };
		draw_line_3d(ctx, o, ax, PPC_COL_RED);
		draw_line_3d(ctx, o, ay, PPC_COL_GREEN);
		draw_line_3d(ctx, o, az, PPC_COL_CYAN);
	}

	if (s_mode == TWIN_MODE_DUAL)
	{
		mat4_t mw = m4_ident();
		/* Shared worktable */
		draw_box_3d(ctx, &mw, 0.65f, 0.85f, 0.08f, 0.0f, 0.0f, 0.24f, 0xFF3C4858UL);
		draw_box_3d(ctx, &mw, 0.16f, 0.16f, 0.14f, 0.0f, 0.0f, 0.35f, PPC_COL_YELLOW);

		compute_fk_generic(s_joints, -0.65f, 0.85f, 0.72f, 0.48f,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
		draw_robot_arm(ctx, &m0, &m1, &m2, &m3, &m4, &m5, &m6,
			0.85f, 0.72f, PPC_COL_ORANGE, PPC_COL_CYAN, 0.82f);

		compute_fk_generic(s_joints_b, 0.65f, 0.85f, 0.72f, 0.48f,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp_b);
		draw_robot_arm(ctx, &m0, &m1, &m2, &m3, &m4, &m5, &m6,
			0.85f, 0.72f, PPC_COL_CYAN, PPC_COL_YELLOW, 0.82f);

		{
			vec3_t pa = { s_tcp[0], s_tcp[1], s_tcp[2] };
			vec3_t pb = { s_tcp_b[0], s_tcp_b[1], s_tcp_b[2] };
			unsigned long lc = (s_dual_dist_mm < 280.0f) ? PPC_COL_RED : PPC_COL_GREEN;
			draw_line_3d(ctx, pa, pb, lc);
			snprintf(buf, sizeof(buf), "CLEAR %.0f mm %s", s_dual_dist_mm,
				(s_dual_dist_mm < 280.0f) ? "SLOW" : "SAFE");
			PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, TWIN_VP_X + 10, TWIN_VP_Y + 22, buf, 1UL, lc);
		}
	}
	else if (s_mode == TWIN_MODE_CNC)
	{
		render_cnc_scene(ctx);
	}
	else
	{
		compute_fk_generic(s_joints, 0.0f, ROBOT_L1, ROBOT_L2, ROBOT_H_BASE,
			&m0, &m1, &m2, &m3, &m4, &m5, &m6, s_tcp);
		draw_robot_arm(ctx, &m0, &m1, &m2, &m3, &m4, &m5, &m6,
			ROBOT_L1, ROBOT_L2, PPC_COL_ORANGE, 0xFF00D4FFUL, 1.0f);

		if (s_mode != TWIN_MODE_MAN)
		{
			mat4_t mt = m4_trans(s_target[0], s_target[1], s_target[2]);
			draw_box_3d(ctx, &mt, 0.07f, 0.07f, 0.07f, 0.0f, 0.0f, 0.0f, PPC_COL_YELLOW);
		}
		for (i = 1; i < TWIN_TRAIL_LEN; i++)
		{
			unsigned int idx0 = (s_trail_head + (unsigned int)i - 1U) % TWIN_TRAIL_LEN;
			unsigned int idx1 = (s_trail_head + (unsigned int)i) % TWIN_TRAIL_LEN;
			vec3_t a = { s_trail[idx0][0], s_trail[idx0][1], s_trail[idx0][2] };
			vec3_t b = { s_trail[idx1][0], s_trail[idx1][1], s_trail[idx1][2] };
			unsigned long tcol = (i > (TWIN_TRAIL_LEN - 24)) ? 0xFF00D4FFUL :
				((i > (TWIN_TRAIL_LEN / 2)) ? 0xFF007FA0UL : 0xFF1E3E52UL);
			draw_line_3d(ctx, a, b, tcol);
		}
	}

	snprintf(buf, sizeof(buf), "TRIS %u  %lu.%lu ms  %s",
		(unsigned int)s_tris_drawn, s_render_us / 1000UL, (s_render_us % 1000UL) / 100UL,
#if defined(__ARM_NEON)
		"NEON"
#else
		"Q16"
#endif
	);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, TWIN_VP_X + 10, TWIN_VP_Y + 8, buf, 1UL, PPC_COL_CYAN);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, TWIN_VP_X + 10, TWIN_VP_Y + TWIN_VP_H - 14,
		"X:RED  Y:GREEN  Z:CYAN", 1UL, PPC_COL_MUTED);

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 682, 64, 330, 112, "KINEMATICS");
		if (PpcUi_Button(ctx, 694, 102, 98, 30, "ROBOT",
			(s_mode == TWIN_MODE_ROBOT) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = TWIN_MODE_ROBOT;
			s_cam_dist = 3.05f;
		}
		if (PpcUi_Button(ctx, 798, 102, 98, 30, "DUAL",
			(s_mode == TWIN_MODE_DUAL) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = TWIN_MODE_DUAL;
			s_cam_dist = 3.20f;
			s_cam_yaw = 48.0f;
		}
		if (PpcUi_Button(ctx, 902, 102, 98, 30, "CNC",
			(s_mode == TWIN_MODE_CNC) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = TWIN_MODE_CNC;
			s_cam_dist = 2.65f;
			s_cam_yaw = 34.0f;
			s_cam_pitch = 26.0f;
		}
		if (PpcUi_Button(ctx, 694, 138, 98, 30, "ORBIT",
			(s_mode == TWIN_MODE_ORBIT) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = TWIN_MODE_ORBIT;
		}
		if (PpcUi_Button(ctx, 798, 138, 98, 30, "MANUAL",
			(s_mode == TWIN_MODE_MAN) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = TWIN_MODE_MAN;
		}
		if (PpcUi_Button(ctx, 902, 138, 98, 30, "RESET", PPC_COL_CYAN) != 0U)
		{
			s_cam_yaw = 42.0f;
			s_cam_pitch = 22.0f;
			s_cam_dist = (s_mode == TWIN_MODE_CNC) ? 2.65f : 3.05f;
		}

		PpcUi_Card(ctx, 682, 184, 330, 272, "JOINTS (DEG)");
	}

	if ((full_redraw != 0U) || (s_mode != TWIN_MODE_MAN))
	{
		if (full_redraw == 0U)
		{
			PpcUi_FillRect(ctx, 692, 222, 310, 228, PPC_COL_SURFACE);
			PpcHalDisp_AddDirtyRect(692, 222, 310, 228);
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[0]);
		if (PpcUi_Slider(ctx, 20, 696, 224, 302, 54, "J1 BASE", &s_joints[0], -180.0f, 180.0f, buf, PPC_COL_ORANGE) != 0U)
		{
			s_mode = TWIN_MODE_MAN;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[1]);
		if (PpcUi_Slider(ctx, 21, 696, 280, 302, 54, "J2 SHLD", &s_joints[1], -80.0f, 80.0f, buf, PPC_COL_CYAN) != 0U)
		{
			s_mode = TWIN_MODE_MAN;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[2]);
		if (PpcUi_Slider(ctx, 22, 696, 336, 302, 54, "J3 ELBW", &s_joints[2], -120.0f, 120.0f, buf, PPC_COL_GREEN) != 0U)
		{
			s_mode = TWIN_MODE_MAN;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[4]);
		if (PpcUi_Slider(ctx, 23, 696, 392, 302, 54, "J5 WRST", &s_joints[4], -120.0f, 120.0f, buf, PPC_COL_YELLOW) != 0U)
		{
			s_mode = TWIN_MODE_MAN;
		}
	}

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 682, 464, 330, 126, "TCP POSE (PLC)");
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[0] * 1000.0f));
		draw_kv(ctx, 696, 502, 302, "TCP X", buf, PPC_COL_RED);
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[1] * 1000.0f));
		draw_kv(ctx, 696, 524, 302, "TCP Y", buf, PPC_COL_GREEN);
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[2] * 1000.0f));
		draw_kv(ctx, 696, 546, 302, "TCP Z", buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%u / %.0f", (unsigned int)s_tris_drawn, s_cam_yaw);
		draw_kv(ctx, 696, 568, 302, "TRI/YAW", buf, PPC_COL_ORANGE);
	}
	else
	{
		unsigned long vw;
		PpcUi_FillRect(ctx, 816, 498, 186, 86, PPC_COL_SURFACE);
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[0] * 1000.0f));
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 502, buf, 2UL, PPC_COL_RED);
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[1] * 1000.0f));
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 524, buf, 2UL, PPC_COL_GREEN);
		snprintf(buf, sizeof(buf), "%d mm", (int)(s_tcp[2] * 1000.0f));
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 546, buf, 2UL, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%u / %.0f", (unsigned int)s_tris_drawn, s_cam_yaw);
		vw = PpcUiFont_MeasureWidth(buf, 2UL);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 696 + 302 - (signed long)vw, 568, buf, 2UL, PPC_COL_ORANGE);
		PpcHalDisp_AddDirtyRect(816, 498, 186, 86);
	}

	s_render_us = PpcHalTouch_GetTicksUs() - t0;
}

void PpcAppTwin3D_PublishTelemetry(void)
{
	gPpcUi.TwinMode = s_mode;
	gPpcUi.TwinTcpX = s_tcp[0] * 1000.0f;
	gPpcUi.TwinTcpY = s_tcp[1] * 1000.0f;
	gPpcUi.TwinTcpZ = s_tcp[2] * 1000.0f;
	gPpcUi.TwinTris = s_tris_drawn;
}
