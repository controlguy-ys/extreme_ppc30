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
	TWIN_TRAIL_LEN = 96
};

#define ROBOT_H_BASE 0.55f
#define ROBOT_L1     1.05f
#define ROBOT_L2     0.90f
#define ROBOT_L_TOOL 0.22f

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

static unsigned short s_zbuf[TWIN_VP_W * TWIN_VP_H];
static unsigned short s_mode = 0U; /* 0=IK PATH, 1=ORBIT, 2=MANUAL */
static float s_joints[6];          /* degrees */
static float s_cam_yaw = 42.0f;
static float s_cam_pitch = 22.0f;
static float s_cam_dist = 3.05f;
static float s_time = 0.0f;
static float s_tcp[3];
static float s_target[3];
static float s_trail[TWIN_TRAIL_LEN][3];
static unsigned int s_trail_head = 0U;
static unsigned long s_step_div = 0UL;
static unsigned short s_tris_drawn = 0U;
static unsigned long s_render_us = 0UL;
static unsigned char s_dragging_cam = 0U;
static signed short s_drag_last_x = 0;
static signed short s_drag_last_y = 0;

/* Current camera frame */
static vec3_t s_cam_pos;
static vec3_t s_cam_right;
static vec3_t s_cam_up;
static vec3_t s_cam_fwd;
static vec3_t s_light_dir;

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
	int i;
	int j;
	int k;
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

static void solve_ik(const float tgt[3], float t_anim)
{
	float tx = tgt[0];
	float ty = tgt[1];
	float tz = tgt[2];
	float q1 = atan2f(ty, tx);
	float wc_r = sqrtf((tx * tx) + (ty * ty));
	float dz = (tz + ROBOT_L_TOOL) - ROBOT_H_BASE;
	float d = sqrtf((wc_r * wc_r) + (dz * dz));
	float d_max = ROBOT_L1 + ROBOT_L2 - 0.05f;
	float cos_q3;
	float q3;
	float phi;
	float alpha;
	float q2;
	float q5;

	if (d < 0.35f) d = 0.35f;
	if (d > d_max) d = d_max;

	cos_q3 = ((d * d) - (ROBOT_L1 * ROBOT_L1) - (ROBOT_L2 * ROBOT_L2)) /
		(2.0f * ROBOT_L1 * ROBOT_L2);
	if (cos_q3 < -1.0f) cos_q3 = -1.0f;
	if (cos_q3 > 1.0f) cos_q3 = 1.0f;

	q3 = acosf(cos_q3);
	phi = atan2f(wc_r, dz);
	alpha = atan2f(ROBOT_L2 * sinf(q3), ROBOT_L1 + (ROBOT_L2 * cosf(q3)));
	q2 = phi - alpha;
	q5 = PPC_PI_F - (q2 + q3);

	s_joints[0] = q1 * RAD2DEG_F;
	s_joints[1] = q2 * RAD2DEG_F;
	s_joints[2] = q3 * RAD2DEG_F;
	s_joints[3] = 20.0f * sinf(t_anim * 0.7f);
	s_joints[4] = q5 * RAD2DEG_F;
	s_joints[5] = t_anim * 55.0f;
}

static void compute_fk(mat4_t *m1, mat4_t *m2, mat4_t *m3, mat4_t *m4, mat4_t *m5, mat4_t *m6)
{
	mat4_t t_base = m4_trans(0.0f, 0.0f, ROBOT_H_BASE);
	mat4_t rz1 = m4_rot_z(s_joints[0] * DEG2RAD_F);
	mat4_t ry2 = m4_rot_y(s_joints[1] * DEG2RAD_F);
	mat4_t t_l1 = m4_trans(0.0f, 0.0f, ROBOT_L1);
	mat4_t ry3 = m4_rot_y(s_joints[2] * DEG2RAD_F);
	mat4_t t_l2 = m4_trans(0.0f, 0.0f, ROBOT_L2);
	mat4_t rz4 = m4_rot_z(s_joints[3] * DEG2RAD_F);
	mat4_t ry5 = m4_rot_y(s_joints[4] * DEG2RAD_F);
	mat4_t t_tool = m4_trans(0.0f, 0.0f, ROBOT_L_TOOL);
	mat4_t rz6 = m4_rot_z(s_joints[5] * DEG2RAD_F);
	mat4_t tmp;

	*m1 = m4_mul(&t_base, &rz1);
	*m2 = m4_mul(m1, &ry2);
	tmp = m4_mul(m2, &t_l1);
	*m3 = m4_mul(&tmp, &ry3);
	tmp = m4_mul(m3, &t_l2);
	*m4 = m4_mul(&tmp, &rz4);
	*m5 = m4_mul(m4, &ry5);
	tmp = m4_mul(m5, &t_tool);
	*m6 = m4_mul(&tmp, &rz6);

	s_tcp[0] = m6->m[0][3];
	s_tcp[1] = m6->m[1][3];
	s_tcp[2] = m6->m[2][3];
}

static void update_camera(void)
{
	float yaw = s_cam_yaw * DEG2RAD_F;
	float pitch = s_cam_pitch * DEG2RAD_F;
	float cy = cosf(yaw);
	float sy = sinf(yaw);
	float cp = cosf(pitch);
	float sp = sinf(pitch);
	vec3_t tgt = { 0.35f, 0.0f, 0.92f };
	vec3_t world_up = { 0.0f, 0.0f, 1.0f };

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
		if ((ix0 == ix1) && (iy0 == iy1))
		{
			break;
		}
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

static void draw_tri_zbuf(ppc_ui_ctx_t *ctx, const vproj_t *p0, const vproj_t *p1,
	const vproj_t *p2, unsigned long base_col)
{
	vec3_t n;
	vec3_t to_cam;
	float ndl;
	unsigned long shaded;
	float area;
	float inv_area;
	float x0, y0, x1, y1, x2, y2;
	float z0, z1, z2;
	signed long min_x, max_x, min_y, max_y;
	signed long py, px;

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

	x0 = p0->sx; y0 = p0->sy; z0 = p0->vz;
	x1 = p1->sx; y1 = p1->sy; z1 = p1->vz;
	x2 = p2->sx; y2 = p2->sy; z2 = p2->vz;

	area = ((x1 - x0) * (y2 - y0)) - ((y1 - y0) * (x2 - x0));
	if (area < 0.0f)
	{
		float tx = x1, ty = y1, tz = z1;
		x1 = x2; y1 = y2; z1 = z2;
		x2 = tx; y2 = ty; z2 = tz;
		area = -area;
	}
	if (area < 0.5f)
	{
		return;
	}
	inv_area = 1.0f / area;

	min_x = (signed long)((x0 < x1) ? ((x0 < x2) ? x0 : x2) : ((x1 < x2) ? x1 : x2));
	max_x = (signed long)((x0 > x1) ? ((x0 > x2) ? x0 : x2) : ((x1 > x2) ? x1 : x2)) + 1;
	min_y = (signed long)((y0 < y1) ? ((y0 < y2) ? y0 : y2) : ((y1 < y2) ? y1 : y2));
	max_y = (signed long)((y0 > y1) ? ((y0 > y2) ? y0 : y2) : ((y1 > y2) ? y1 : y2)) + 1;

	if (min_x < TWIN_VP_X) min_x = TWIN_VP_X;
	if (max_x >= (TWIN_VP_X + TWIN_VP_W)) max_x = TWIN_VP_X + TWIN_VP_W - 1;
	if (min_y < TWIN_VP_Y) min_y = TWIN_VP_Y;
	if (max_y >= (TWIN_VP_Y + TWIN_VP_H)) max_y = TWIN_VP_Y + TWIN_VP_H - 1;
	if ((min_x > max_x) || (min_y > max_y))
	{
		return;
	}

	s_tris_drawn++;

	{
		float a01 = y0 - y1, b01 = x1 - x0;
		float a12 = y1 - y2, b12 = x2 - x1;
		float a20 = y2 - y0, b20 = x0 - x2;
		float pxs = (float)min_x + 0.5f;
		float pys = (float)min_y + 0.5f;
		float w0_row = (a12 * (pxs - x1)) + (b12 * (pys - y1));
		float w1_row = (a20 * (pxs - x2)) + (b20 * (pys - y2));
		float w2_row = (a01 * (pxs - x0)) + (b01 * (pys - y0));

		for (py = min_y; py <= max_y; py++)
		{
			float w0 = w0_row;
			float w1 = w1_row;
			float w2 = w2_row;
			unsigned long zrow = (unsigned long)(py - TWIN_VP_Y) * (unsigned long)TWIN_VP_W;
			unsigned long *fbr = ctx->fb + ((unsigned long)py * ctx->w);

			for (px = min_x; px <= max_x; px++)
			{
				if ((w0 >= 0.0f) && (w1 >= 0.0f) && (w2 >= 0.0f))
				{
					float vz = ((w0 * z0) + (w1 * z1) + (w2 * z2)) * inv_area;
					long zi = (long)((vz - 0.15f) * 6553.5f);
					unsigned short z16;
					unsigned long zidx;

					if (zi < 0) zi = 0;
					if (zi > 65534) zi = 65534;
					z16 = (unsigned short)zi;
					zidx = zrow + (unsigned long)(px - TWIN_VP_X);
					if (z16 < s_zbuf[zidx])
					{
						s_zbuf[zidx] = z16;
						fbr[(unsigned long)px] = shaded;
					}
				}
				w0 += a12;
				w1 += a20;
				w2 += a01;
			}
			w0_row += b12;
			w1_row += b20;
			w2_row += b01;
		}
	}
}

static void draw_box_3d(ppc_ui_ctx_t *ctx, const mat4_t *M,
	float sx, float sy, float sz, float cx, float cy, float cz, unsigned long col)
{
	float hx = sx * 0.5f;
	float hy = sy * 0.5f;
	float hz = sz * 0.5f;
	vproj_t v[8];
	static const unsigned char faces[6][4] =
	{
		{ 4, 5, 6, 7 }, /* +Z */
		{ 0, 3, 2, 1 }, /* -Z */
		{ 1, 2, 6, 5 }, /* +X */
		{ 3, 0, 4, 7 }, /* -X */
		{ 2, 3, 7, 6 }, /* +Y */
		{ 0, 1, 5, 4 }  /* -Y */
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
	mat4_t m1, m2, m3, m4, m5, m6;

	s_mode = 0U;
	s_cam_yaw = 42.0f;
	s_cam_pitch = 22.0f;
	s_cam_dist = 3.05f;
	s_time = 0.0f;
	s_step_div = 0UL;
	s_tris_drawn = 0U;
	s_render_us = 0UL;
	s_dragging_cam = 0U;
	s_trail_head = 0U;

	s_light_dir.x = 0.55f;
	s_light_dir.y = -0.45f;
	s_light_dir.z = 0.72f;
	s_light_dir = v3_norm(s_light_dir);

	/* Pre-seed 64 trajectory points along the figure-8 IK path */
	for (i = 0U; i < TWIN_TRAIL_LEN; i++)
	{
		float ts = -((float)(TWIN_TRAIL_LEN - 1U - i) * 0.04f);
		eval_ik_target(ts, s_trail[i]);
	}
	s_trail_head = 0U;

	eval_ik_target(0.0f, s_target);
	solve_ik(s_target, 0.0f);
	compute_fk(&m1, &m2, &m3, &m4, &m5, &m6);
	memset(s_zbuf, 0xFF, sizeof(s_zbuf));
}

void PpcAppTwin3D_Step(float dt)
{
	mat4_t m1, m2, m3, m4, m5, m6;

	s_step_div++;
	if ((s_mode == 0U) || (s_mode == 1U))
	{
		s_time += dt * 1.15f;
		eval_ik_target(s_time, s_target);
		solve_ik(s_target, s_time);
		if (s_mode == 1U)
		{
			s_cam_yaw += 18.0f * dt;
			if (s_cam_yaw >= 360.0f) s_cam_yaw -= 360.0f;
		}
	}

	compute_fk(&m1, &m2, &m3, &m4, &m5, &m6);

	if ((s_step_div & 1UL) == 0UL)
	{
		s_trail[s_trail_head][0] = s_tcp[0];
		s_trail[s_trail_head][1] = s_tcp[1];
		s_trail[s_trail_head][2] = s_tcp[2];
		s_trail_head = (s_trail_head + 1U) % TWIN_TRAIL_LEN;
	}
}

void PpcAppTwin3D_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	const unsigned long col_orange   = 0xFFFF7900UL;
	const unsigned long col_gunmetal = 0xFF3C4858UL;
	const unsigned long col_titan    = 0xFF6F8094UL;
	const unsigned long col_tcp      = 0xFF00D4FFUL;
	mat4_t m0, m1, m2, m3, m4, m5, m6;
	unsigned long t0 = PpcHalTouch_GetTicksUs();
	signed long i;
	char buf[32];

	/* Handle touch drag orbiting on 3D viewport */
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

	/* Left 3D Viewport Card */
	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 64, 660, 526, "6-DOF DIGITAL TWIN (DRAG TO ORBIT)");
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

	/* Floor grid at z = 0 */
	for (i = -4; i <= 4; i++)
	{
		float c = (float)i * 0.45f;
		vec3_t a = { -1.8f, c, 0.0f };
		vec3_t b = {  1.8f, c, 0.0f };
		vec3_t d = { c, -1.8f, 0.0f };
		vec3_t e = { c,  1.8f, 0.0f };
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

	/* Compute robot FK chain */
	m0 = m4_ident();
	compute_fk(&m1, &m2, &m3, &m4, &m5, &m6);

	/* Robot geometry (layered links, joints, dual gripper, cyan TCP beacon) */
	draw_box_3d(ctx, &m0, 0.62f, 0.62f, 0.14f, 0.0f, 0.0f, 0.07f, col_gunmetal);
	draw_box_3d(ctx, &m0, 0.44f, 0.44f, 0.22f, 0.0f, 0.0f, 0.25f, col_titan);
	draw_box_3d(ctx, &m1, 0.36f, 0.34f, 0.24f, 0.0f, 0.0f, -0.06f, col_orange);
	draw_box_3d(ctx, &m1, 0.22f, 0.42f, 0.22f, 0.0f, 0.0f, 0.00f, col_gunmetal);

	/* Lower arm (L1 = 1.05) */
	draw_box_3d(ctx, &m2, 0.16f, 0.18f, ROBOT_L1 * 0.92f, 0.0f, 0.0f, ROBOT_L1 * 0.5f, col_orange);
	draw_box_3d(ctx, &m2, 0.20f, 0.24f, 0.14f, 0.0f, 0.0f, 0.22f, col_titan);
	draw_box_3d(ctx, &m3, 0.20f, 0.34f, 0.20f, 0.0f, 0.0f, 0.0f, col_gunmetal);

	/* Forearm (L2 = 0.90) */
	draw_box_3d(ctx, &m3, 0.13f, 0.15f, ROBOT_L2 * 0.90f, 0.0f, 0.0f, ROBOT_L2 * 0.46f, col_titan);
	draw_box_3d(ctx, &m3, 0.15f, 0.17f, 0.16f, 0.0f, 0.0f, ROBOT_L2 * 0.20f, col_orange);

	/* Wrist + Tool + Parallel Gripper */
	draw_box_3d(ctx, &m4, 0.15f, 0.22f, 0.14f, 0.0f, 0.0f, 0.0f, col_gunmetal);
	draw_box_3d(ctx, &m5, 0.13f, 0.13f, 0.12f, 0.0f, 0.0f, 0.07f, col_orange);
	draw_box_3d(ctx, &m6, 0.16f, 0.06f, 0.05f, 0.0f, 0.0f, -0.07f, col_titan);
	draw_box_3d(ctx, &m6, 0.03f, 0.04f, 0.11f, -0.06f, 0.0f, -0.01f, col_gunmetal);
	draw_box_3d(ctx, &m6, 0.03f, 0.04f, 0.11f,  0.06f, 0.0f, -0.01f, col_gunmetal);
	draw_box_3d(ctx, &m6, 0.06f, 0.06f, 0.06f, 0.0f, 0.0f, 0.0f, col_tcp);

	/* Target crosshair cube in IK/Orbit modes */
	if (s_mode != 2U)
	{
		mat4_t mt = m4_trans(s_target[0], s_target[1], s_target[2]);
		draw_box_3d(ctx, &mt, 0.07f, 0.07f, 0.07f, 0.0f, 0.0f, 0.0f, PPC_COL_YELLOW);
	}

	/* 3D TCP trail polyline */
	for (i = 1; i < TWIN_TRAIL_LEN; i++)
	{
		unsigned int idx0 = (s_trail_head + (unsigned int)i - 1U) % TWIN_TRAIL_LEN;
		unsigned int idx1 = (s_trail_head + (unsigned int)i) % TWIN_TRAIL_LEN;
		vec3_t a = { s_trail[idx0][0], s_trail[idx0][1], s_trail[idx0][2] };
		vec3_t b = { s_trail[idx1][0], s_trail[idx1][1], s_trail[idx1][2] };
		unsigned long tcol = (i > (TWIN_TRAIL_LEN - 24)) ? col_tcp :
			((i > (TWIN_TRAIL_LEN / 2)) ? 0xFF007FA0UL : 0xFF1E3E52UL);
		draw_line_3d(ctx, a, b, tcol);
	}

	/* Viewport overlay stats */
	snprintf(buf, sizeof(buf), "TRIS %u  %lu.%lu ms",
		(unsigned int)s_tris_drawn, s_render_us / 1000UL, (s_render_us % 1000UL) / 100UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, TWIN_VP_X + 10, TWIN_VP_Y + 8, buf, 1UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, TWIN_VP_X + 10, TWIN_VP_Y + TWIN_VP_H - 14,
		"X:RED  Y:GREEN  Z:CYAN", 1UL, PPC_COL_MUTED);

	/* Right Column: Kinematics */
	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 682, 64, 330, 112, "KINEMATICS");
		if (PpcUi_Button(ctx, 694, 102, 98, 30, "IK PATH",
			(s_mode == 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = 0U;
		}
		if (PpcUi_Button(ctx, 798, 102, 98, 30, "ORBIT",
			(s_mode == 1U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = 1U;
		}
		if (PpcUi_Button(ctx, 902, 102, 98, 30, "MANUAL",
			(s_mode == 2U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
		{
			s_mode = 2U;
		}
		if (PpcUi_Button(ctx, 694, 138, 98, 30, "ZOOM -", PPC_COL_BORDER_HI) != 0U)
		{
			s_cam_dist += 0.4f;
			if (s_cam_dist > 6.5f) s_cam_dist = 6.5f;
		}
		if (PpcUi_Button(ctx, 798, 138, 98, 30, "ZOOM +", PPC_COL_BORDER_HI) != 0U)
		{
			s_cam_dist -= 0.4f;
			if (s_cam_dist < 2.2f) s_cam_dist = 2.2f;
		}
		if (PpcUi_Button(ctx, 902, 138, 98, 30, "RESET", PPC_COL_CYAN) != 0U)
		{
			s_cam_yaw = 42.0f;
			s_cam_pitch = 22.0f;
			s_cam_dist = 3.05f;
		}

		/* Right Column: Joint Sliders */
		PpcUi_Card(ctx, 682, 184, 330, 272, "JOINTS (DEG)");
	}

	if ((full_redraw != 0U) || (s_mode != 2U))
	{
		if (full_redraw == 0U)
		{
			PpcUi_FillRect(ctx, 692, 222, 310, 228, PPC_COL_SURFACE);
			PpcHalDisp_AddDirtyRect(692, 222, 310, 228);
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[0]);
		if (PpcUi_Slider(ctx, 20, 696, 224, 302, 54, "J1 BASE", &s_joints[0], -180.0f, 180.0f, buf, PPC_COL_ORANGE) != 0U)
		{
			s_mode = 2U;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[1]);
		if (PpcUi_Slider(ctx, 21, 696, 280, 302, 54, "J2 SHLD", &s_joints[1], -80.0f, 80.0f, buf, PPC_COL_CYAN) != 0U)
		{
			s_mode = 2U;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[2]);
		if (PpcUi_Slider(ctx, 22, 696, 336, 302, 54, "J3 ELBW", &s_joints[2], -120.0f, 120.0f, buf, PPC_COL_GREEN) != 0U)
		{
			s_mode = 2U;
		}
		snprintf(buf, sizeof(buf), "%.0f", s_joints[4]);
		if (PpcUi_Slider(ctx, 23, 696, 392, 302, 54, "J5 WRST", &s_joints[4], -120.0f, 120.0f, buf, PPC_COL_YELLOW) != 0U)
		{
			s_mode = 2U;
		}
	}

	/* Right Column: TCP Pose Readout */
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
