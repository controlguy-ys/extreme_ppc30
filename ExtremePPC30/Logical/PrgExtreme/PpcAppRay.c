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
#include "PpcAppRay.h"

#ifndef PPC_PI_F
#define PPC_PI_F 3.14159265358979323846f
#endif

#define RAY_DEG2RAD (PPC_PI_F / 180.0f)

enum
{
	RAY_VP_X = 22,
	RAY_VP_Y = 104,
	RAY_VP_W = 640,
	RAY_VP_H = 464,
	RAY_HI_W = 320,
	RAY_HI_H = 232,
	RAY_LO_W = 160,
	RAY_LO_H = 116,
	RAY_SCENE_WHITTED = 0U,
	RAY_SCENE_META = 1U,
	RAY_SCENE_MANDEL = 2U
};

typedef struct
{
	float x;
	float y;
	float z;
} rv3_t;

typedef struct
{
	rv3_t c;
	float r;
	float r2;
	float inv_r;
	rv3_t col;
	float refl;
	float spec;
} rsphere_t;

/* Aligned static framebuffer (zero large stack usage on AR6 Cyclic#8) */
static unsigned long s_ray_buf[RAY_HI_W * RAY_HI_H] __attribute__((aligned(64)));

static unsigned short s_scene = RAY_SCENE_WHITTED;
static unsigned char s_auto_orbit = 1U;
static unsigned char s_hi_res = 0U; /* 0=160x116 (realtime default), 1=320x232 */
static float s_light_az = 48.0f;
static float s_reflect = 0.68f;
static float s_zoom = 3.55f;
static float s_cam_yaw = 32.0f;
static float s_cam_pitch = 20.0f;
static float s_time = 0.0f;

static unsigned char s_dragging = 0U;
static signed short s_drag_x = 0;
static signed short s_drag_y = 0;

static unsigned long s_trace_us = 0UL;
static unsigned long s_rays_per_frame = 0UL;
static float s_mrays = 0.0f;
static unsigned long s_last_tel_ms = 0UL;

static rsphere_t s_spheres[3];
static rv3_t s_meta[5];
static rv3_t s_cam_pos;
static rv3_t s_cam_right;
static rv3_t s_cam_up;
static rv3_t s_cam_fwd;
static rv3_t s_light_dir;

static inline float r_clamp01(float v)
{
	if (v < 0.0f) return 0.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

static inline rv3_t rv_add(rv3_t a, rv3_t b)
{
	rv3_t r = { a.x + b.x, a.y + b.y, a.z + b.z };
	return r;
}

static inline rv3_t rv_sub(rv3_t a, rv3_t b)
{
	rv3_t r = { a.x - b.x, a.y - b.y, a.z - b.z };
	return r;
}

static inline rv3_t rv_mul(rv3_t a, float s)
{
	rv3_t r = { a.x * s, a.y * s, a.z * s };
	return r;
}

static inline float rv_dot(rv3_t a, rv3_t b)
{
	return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}

static inline rv3_t rv_cross(rv3_t a, rv3_t b)
{
	rv3_t r = {
		a.y * b.z - a.z * b.y,
		a.z * b.x - a.x * b.z,
		a.x * b.y - a.y * b.x
	};
	return r;
}

static rv3_t rv_norm(rv3_t a)
{
	float len2 = rv_dot(a, a);
	rv3_t r = { 0.0f, 1.0f, 0.0f };
	if (len2 > 1.0e-10f)
	{
		float inv = 1.0f / sqrtf(len2);
		r.x = a.x * inv; r.y = a.y * inv; r.z = a.z * inv;
	}
	return r;
}

static inline unsigned long pack_rgb(float r, float g, float b)
{
	unsigned long ri = (unsigned long)(r_clamp01(r) * 255.0f + 0.5f);
	unsigned long gi = (unsigned long)(r_clamp01(g) * 255.0f + 0.5f);
	unsigned long bi = (unsigned long)(r_clamp01(b) * 255.0f + 0.5f);
	return 0xFF000000UL | (ri << 16) | (gi << 8) | bi;
}

static inline int hit_bsphere(rv3_t ro, rv3_t rd, rv3_t ctr, float r2, float *t_enter)
{
	rv3_t oc = rv_sub(ro, ctr);
	float b = rv_dot(oc, rd);
	float c = rv_dot(oc, oc) - r2;
	float disc = (b * b) - c;
	if (disc <= 0.0f) return 0;
	if (c <= 0.0f) { *t_enter = 0.0f; return 1; }
	if (b >= 0.0f) return 0;
	{
		float t = -b - sqrtf(disc);
		*t_enter = (t > 0.0f) ? t : 0.0f;
		return 1;
	}
}

static void update_scene_state(void)
{
	float yaw_r = s_cam_yaw * RAY_DEG2RAD;
	float pit_r = s_cam_pitch * RAY_DEG2RAD;
	float laz_r = s_light_az * RAY_DEG2RAD;
	float cp = cosf(pit_r);
	float dist = (s_scene == RAY_SCENE_MANDEL) ? (s_zoom * 0.72f) : s_zoom;
	rv3_t target = { 0.0f, (s_scene == RAY_SCENE_MANDEL) ? 0.0f : 0.08f, 0.0f };
	rv3_t world_up = { 0.0f, 1.0f, 0.0f };

	s_cam_pos.x = target.x + dist * cp * sinf(yaw_r);
	s_cam_pos.y = target.y + dist * sinf(pit_r);
	s_cam_pos.z = target.z + dist * cp * cosf(yaw_r);
	if ((s_scene != RAY_SCENE_MANDEL) && (s_cam_pos.y < -0.30f)) s_cam_pos.y = -0.30f;

	s_cam_fwd = rv_norm(rv_sub(target, s_cam_pos));
	s_cam_right = rv_norm(rv_cross(s_cam_fwd, world_up));
	s_cam_up = rv_cross(s_cam_right, s_cam_fwd);

	s_light_dir = rv_norm((rv3_t){ cosf(laz_r) * 0.78f, 0.82f, sinf(laz_r) * 0.78f });

	/* Separated Whitted orbits (min clearance above y=-0.85 floor and between spheres) */
	s_spheres[0].c = (rv3_t){ 0.0f, 0.24f + 0.10f * sinf(s_time * 1.4f), 0.0f };
	s_spheres[0].r = 0.56f; s_spheres[0].r2 = 0.56f * 0.56f; s_spheres[0].inv_r = 1.0f / 0.56f;
	s_spheres[0].col = (rv3_t){ 0.90f, 0.93f, 0.98f };
	s_spheres[0].refl = 0.84f * s_reflect; s_spheres[0].spec = 1.0f;

	s_spheres[1].c = (rv3_t){ 1.36f * cosf(s_time * 0.9f), -0.10f + 0.18f * sinf(s_time * 1.9f), 1.36f * sinf(s_time * 0.9f) };
	s_spheres[1].r = 0.38f; s_spheres[1].r2 = 0.38f * 0.38f; s_spheres[1].inv_r = 1.0f / 0.38f;
	s_spheres[1].col = (rv3_t){ 1.00f, 0.48f, 0.08f };
	s_spheres[1].refl = 0.52f * s_reflect; s_spheres[1].spec = 0.9f;

	s_spheres[2].c = (rv3_t){ 1.36f * cosf(s_time * 0.9f + 3.14159f), -0.04f + 0.20f * cosf(s_time * 1.6f), 1.36f * sinf(s_time * 0.9f + 3.14159f) };
	s_spheres[2].r = 0.36f; s_spheres[2].r2 = 0.36f * 0.36f; s_spheres[2].inv_r = 1.0f / 0.36f;
	s_spheres[2].col = (rv3_t){ 0.06f, 0.78f, 1.00f };
	s_spheres[2].refl = 0.62f * s_reflect; s_spheres[2].spec = 0.95f;

	/* 5 liquid metaballs inside bounding sphere r=1.65 around (0, 0.08, 0) */
	s_meta[0] = (rv3_t){ 0.76f * sinf(s_time * 1.1f), 0.16f + 0.24f * cosf(s_time * 1.5f), 0.56f * cosf(s_time * 0.8f) };
	s_meta[1] = (rv3_t){ -0.80f * cosf(s_time * 0.9f), 0.08f + 0.28f * sinf(s_time * 1.3f), 0.62f * sinf(s_time * 1.0f) };
	s_meta[2] = (rv3_t){ 0.48f * cosf(s_time * 1.6f), 0.56f * sinf(s_time * 1.1f) + 0.22f, -0.68f * sinf(s_time * 1.2f) };
	s_meta[3] = (rv3_t){ -0.44f * sinf(s_time * 1.3f), -0.14f + 0.18f * cosf(s_time * 2.0f), -0.60f * cosf(s_time * 0.9f) };
	s_meta[4] = (rv3_t){ 0.14f * sinf(s_time * 2.2f), 0.12f + 0.14f * sinf(s_time * 1.7f), 0.12f * cosf(s_time * 1.8f) };
}

static inline rv3_t sample_sky(rv3_t d)
{
	float t = r_clamp01(d.y * 0.65f + 0.35f);
	float sun = rv_dot(d, s_light_dir);
	float sg = 0.0f;
	if (sun > 0.0f)
	{
		float s2 = sun * sun;
		sg = s2 * s2 * s2 * 0.85f;
	}
	return (rv3_t){
		(0.06f * (1.0f - t)) + (0.09f * t) + sg,
		(0.09f * (1.0f - t)) + (0.20f * t) + (0.76f * sg),
		(0.16f * (1.0f - t)) + (0.44f * t) + (0.42f * sg)
	};
}

static inline rv3_t sample_checker_aa(float px, float pz, float dist)
{
	int parity = ((int)(px * 1.15f + 2048.0f) + (int)(pz * 1.15f + 2048.0f)) & 1;
	rv3_t base = (parity != 0) ? (rv3_t){ 0.74f, 0.79f, 0.86f } : (rv3_t){ 0.09f, 0.13f, 0.19f };
	float aa = r_clamp01((dist - 4.0f) * 0.11f);
	if (aa > 0.0f)
	{
		float k = 1.0f - aa;
		base.x = base.x * k + 0.38f * aa;
		base.y = base.y * k + 0.42f * aa;
		base.z = base.z * k + 0.48f * aa;
	}
	return base;
}

static float trace_hit_scalar(rv3_t ro, rv3_t rd, int skip_id, int *hit_id, rv3_t *hit_n)
{
	float best_t = 1.0e20f;
	int best_id = -1;
	int i;

	for (i = 0; i < 3; i++)
	{
		rv3_t oc;
		float b;
		if (i == skip_id) continue;
		oc = rv_sub(ro, s_spheres[i].c);
		b = rv_dot(oc, rd);
		if (b < 0.0f)
		{
			float c = rv_dot(oc, oc) - s_spheres[i].r2;
			float disc = (b * b) - c;
			if (disc > 0.0f)
			{
				float t = -b - sqrtf(disc);
				if ((t > 0.002f) && (t < best_t))
				{
					best_t = t;
					best_id = i;
				}
			}
		}
	}

	if ((skip_id != 3) && (rd.y < -1.0e-4f))
	{
		float tp = (-0.85f - ro.y) / rd.y;
		if ((tp > 0.002f) && (tp < best_t) && (tp < 40.0f))
		{
			best_t = tp;
			best_id = 3;
		}
	}

	*hit_id = best_id;
	if (best_id >= 0)
	{
		if (best_id == 3)
		{
			*hit_n = (rv3_t){ 0.0f, 1.0f, 0.0f };
		}
		else
		{
			rv3_t p = rv_add(ro, rv_mul(rd, best_t));
			*hit_n = rv_mul(rv_sub(p, s_spheres[best_id].c), s_spheres[best_id].inv_r);
		}
	}
	return best_t;
}

static inline float shadow_factor_fast(rv3_t p, rv3_t ldir, int skip_id)
{
	int i;
	for (i = 0; i < 3; i++)
	{
		rv3_t oc;
		float b;
		if (i == skip_id) continue;
		oc = rv_sub(p, s_spheres[i].c);
		b = rv_dot(oc, ldir);
		if (b < 0.0f)
		{
			float c = rv_dot(oc, oc) - s_spheres[i].r2;
			if ((c > 0.0f) && ((b * b) > c)) return 0.24f;
		}
	}
	return 1.0f;
}

static rv3_t shade_whitted_hit(rv3_t ro, rv3_t rd, float t, int id, rv3_t n, int allow_refl, unsigned long *ray_cnt)
{
	rv3_t p = rv_add(ro, rv_mul(rd, t));
	rv3_t base, col;
	float ndl, sh, diff, spec, refl_k, fog;
	float sp = 0.0f;

	if (id == 3)
	{
		base = sample_checker_aa(p.x, p.z, t + (allow_refl ? 0.0f : 6.0f));
		refl_k = (t <= 12.0f) ? (0.36f * s_reflect) : 0.0f;
		spec = 0.22f;
	}
	else
	{
		base = s_spheres[id].col;
		refl_k = s_spheres[id].refl;
		spec = s_spheres[id].spec;
	}

	ndl = rv_dot(n, s_light_dir);
	if (allow_refl != 0)
	{
		sh = shadow_factor_fast(rv_add(p, rv_mul(n, 0.012f)), s_light_dir, id);
		(*ray_cnt)++;
		diff = (ndl > 0.0f) ? (ndl * sh) : 0.0f;
		if ((sh > 0.5f) && (ndl > 0.0f))
		{
			rv3_t h = rv_norm(rv_sub(s_light_dir, rd));
			float ndh = rv_dot(n, h);
			if (ndh > 0.0f)
			{
				float s2 = ndh * ndh;
				float s4 = s2 * s2;
				float s8 = s4 * s4;
				float s16 = s8 * s8;
				sp = s16 * s4 * spec;
			}
		}
	}
	else
	{
		diff = (ndl > 0.0f) ? ndl : 0.0f;
	}

	col.x = base.x * (0.20f + 0.82f * diff) + sp;
	col.y = base.y * (0.22f + 0.80f * diff) + sp;
	col.z = base.z * (0.25f + 0.78f * diff) + sp;

	if ((allow_refl != 0) && (refl_k > 0.02f))
	{
		float ddn = rv_dot(rd, n);
		rv3_t rdir = rv_sub(rd, rv_mul(n, 2.0f * ddn));
		rv3_t rorg = rv_add(p, rv_mul(n, 0.012f));
		int rid;
		rv3_t rn;
		float rt = trace_hit_scalar(rorg, rdir, id, &rid, &rn);
		rv3_t rcol;
		(*ray_cnt)++;
		if (rid >= 0)
		{
			rcol = shade_whitted_hit(rorg, rdir, rt, rid, rn, 0, ray_cnt);
		}
		else
		{
			rcol = sample_sky(rdir);
		}
		if (id != 3)
		{
			float one_m = 1.0f - refl_k;
			col.x = col.x * one_m + rcol.x * refl_k * (0.55f + 0.45f * base.x);
			col.y = col.y * one_m + rcol.y * refl_k * (0.55f + 0.45f * base.y);
			col.z = col.z * one_m + rcol.z * refl_k * (0.55f + 0.45f * base.z);
		}
		else
		{
			float one_m = 1.0f - refl_k;
			col.x = col.x * one_m + rcol.x * refl_k;
			col.y = col.y * one_m + rcol.y * refl_k;
			col.z = col.z * one_m + rcol.z * refl_k;
		}
	}

	fog = (id == 3) ? r_clamp01((t - 7.0f) * 0.045f) : 0.0f;
	if (fog > 0.0f)
	{
		float k = 1.0f - fog;
		col.x = col.x * k + 0.07f * fog;
		col.y = col.y * k + 0.11f * fog;
		col.z = col.z * k + 0.19f * fog;
	}
	return col;
}

#if defined(__ARM_NEON)
static inline float32x4_t neon_rsqrt(float32x4_t x)
{
	float32x4_t safe = vmaxq_f32(x, vdupq_n_f32(1.0e-8f));
	float32x4_t est = vrsqrteq_f32(safe);
	est = vmulq_f32(est, vrsqrtsq_f32(vmulq_f32(safe, est), est));
	est = vmulq_f32(est, vrsqrtsq_f32(vmulq_f32(safe, est), est));
	return est;
}

static inline float32x4_t neon_recip(float32x4_t x)
{
	float32x4_t est = vrecpeq_f32(x);
	est = vmulq_f32(est, vrecpsq_f32(x, est));
	est = vmulq_f32(est, vrecpsq_f32(x, est));
	return est;
}

static void render_whitted_neon(int rw, int rh, unsigned long *ray_cnt)
{
	float inv_h = 1.0f / (float)rh;
	float aspect = (float)rw * inv_h;
	float fov_scale = 0.88f;
	float32x4_t oy = vdupq_n_f32(s_cam_pos.y);
	float32x4_t fx = vdupq_n_f32(s_cam_fwd.x);
	float32x4_t fy = vdupq_n_f32(s_cam_fwd.y);
	float32x4_t fz = vdupq_n_f32(s_cam_fwd.z);
	float32x4_t rx = vdupq_n_f32(s_cam_right.x);
	float32x4_t ry = vdupq_n_f32(s_cam_right.y);
	float32x4_t rz = vdupq_n_f32(s_cam_right.z);
	float32x4_t ux = vdupq_n_f32(s_cam_up.x);
	float32x4_t uy = vdupq_n_f32(s_cam_up.y);
	float32x4_t uz = vdupq_n_f32(s_cam_up.z);
	float32x4_t eps = vdupq_n_f32(0.002f);
	float32x4_t zero = vdupq_n_f32(0.0f);
	float32x4_t far_t = vdupq_n_f32(1.0e20f);
	float32x4_t floor_y = vdupq_n_f32(-0.85f);
	float32x4_t neg_eps = vdupq_n_f32(-1.0e-4f);
	float32x4_t max_tp = vdupq_n_f32(40.0f);
	float32x4_t lanes = { 0.0f, 1.0f, 2.0f, 3.0f };
	float ocx_s[3], ocy_s[3], ocz_s[3], occ_s[3];
	int y, x, i;
	float step_u = (2.0f * fov_scale * aspect) * inv_h;

	for (i = 0; i < 3; i++)
	{
		float dx = s_cam_pos.x - s_spheres[i].c.x;
		float dy = s_cam_pos.y - s_spheres[i].c.y;
		float dz = s_cam_pos.z - s_spheres[i].c.z;
		ocx_s[i] = dx; ocy_s[i] = dy; ocz_s[i] = dz;
		occ_s[i] = (dx * dx) + (dy * dy) + (dz * dz) - s_spheres[i].r2;
	}

	for (y = 0; y < rh; y++)
	{
		float sy = (1.0f - 2.0f * ((float)y + 0.5f) * inv_h) * fov_scale;
		float32x4_t v_sy = vdupq_n_f32(sy);
		float32x4_t bx = vmlaq_f32(fx, ux, v_sy);
		float32x4_t by = vmlaq_f32(fy, uy, v_sy);
		float32x4_t bz = vmlaq_f32(fz, uz, v_sy);
		unsigned long *row = s_ray_buf + (y * rw);

		for (x = 0; x < rw; x += 4)
		{
			float sx0 = (2.0f * ((float)x + 0.5f) * inv_h - aspect) * fov_scale;
			float32x4_t u = vmlaq_f32(vdupq_n_f32(sx0), lanes, vdupq_n_f32(step_u));
			float32x4_t dx = vmlaq_f32(bx, rx, u);
			float32x4_t dy = vmlaq_f32(by, ry, u);
			float32x4_t dz = vmlaq_f32(bz, rz, u);
			float32x4_t len2 = vmlaq_f32(vmlaq_f32(vmulq_f32(dx, dx), dy, dy), dz, dz);
			float32x4_t invl = neon_rsqrt(len2);
			float32x4_t best_t = far_t;
			int32x4_t best_id = vdupq_n_s32(-1);
			float hit_t[4], rdx_a[4], rdy_a[4], rdz_a[4];
			int32_t hit_id[4];
			int k;

			dx = vmulq_f32(dx, invl);
			dy = vmulq_f32(dy, invl);
			dz = vmulq_f32(dz, invl);

			for (i = 0; i < 3; i++)
			{
				float32x4_t b = vmlaq_f32(vmlaq_f32(vmulq_f32(vdupq_n_f32(ocx_s[i]), dx),
					vdupq_n_f32(ocy_s[i]), dy), vdupq_n_f32(ocz_s[i]), dz);
				float32x4_t disc = vsubq_f32(vmulq_f32(b, b), vdupq_n_f32(occ_s[i]));
				uint32x4_t m_disc = vandq_u32(vcltq_f32(b, zero), vcgtq_f32(disc, zero));
				float32x4_t sdisc = vmulq_f32(disc, neon_rsqrt(disc));
				float32x4_t t = vsubq_f32(vnegq_f32(b), sdisc);
				uint32x4_t m_hit = vandq_u32(m_disc, vandq_u32(vcgtq_f32(t, eps), vcltq_f32(t, best_t)));
				best_t = vbslq_f32(m_hit, t, best_t);
				best_id = vbslq_s32(m_hit, vdupq_n_s32(i), best_id);
			}

			{
				uint32x4_t m_dn = vcltq_f32(dy, neg_eps);
				float32x4_t tp = vmulq_f32(vsubq_f32(floor_y, oy), neon_recip(vminq_f32(dy, neg_eps)));
				uint32x4_t m_hit = vandq_u32(m_dn, vandq_u32(vcgtq_f32(tp, eps),
					vandq_u32(vcltq_f32(tp, best_t), vcltq_f32(tp, max_tp))));
				best_t = vbslq_f32(m_hit, tp, best_t);
				best_id = vbslq_s32(m_hit, vdupq_n_s32(3), best_id);
			}

			vst1q_f32(hit_t, best_t);
			vst1q_s32(hit_id, best_id);
			vst1q_f32(rdx_a, dx);
			vst1q_f32(rdy_a, dy);
			vst1q_f32(rdz_a, dz);
			(*ray_cnt) += 4UL;

			for (k = 0; k < 4; k++)
			{
				rv3_t rd = { rdx_a[k], rdy_a[k], rdz_a[k] };
				int id = (int)hit_id[k];
				rv3_t col;
				if (id >= 0)
				{
					rv3_t n;
					if (id == 3)
					{
						n = (rv3_t){ 0.0f, 1.0f, 0.0f };
					}
					else
					{
						rv3_t p = rv_add(s_cam_pos, rv_mul(rd, hit_t[k]));
						n = rv_mul(rv_sub(p, s_spheres[id].c), s_spheres[id].inv_r);
					}
					col = shade_whitted_hit(s_cam_pos, rd, hit_t[k], id, n, 1, ray_cnt);
				}
				else
				{
					col = sample_sky(rd);
				}
				row[x + k] = pack_rgb(col.x, col.y, col.z);
			}
		}
	}
}
#else
static void render_whitted_scalar(int rw, int rh, unsigned long *ray_cnt)
{
	float inv_h = 1.0f / (float)rh;
	float aspect = (float)rw * inv_h;
	float fov_scale = 0.88f;
	int y, x;

	for (y = 0; y < rh; y++)
	{
		float sy = (1.0f - 2.0f * ((float)y + 0.5f) * inv_h) * fov_scale;
		unsigned long *row = s_ray_buf + (y * rw);
		for (x = 0; x < rw; x++)
		{
			float sx = (2.0f * ((float)x + 0.5f) * inv_h - aspect) * fov_scale;
			rv3_t rd = rv_norm(rv_add(rv_add(s_cam_fwd, rv_mul(s_cam_right, sx)), rv_mul(s_cam_up, sy)));
			int id;
			rv3_t n;
			float t = trace_hit_scalar(s_cam_pos, rd, -1, &id, &n);
			rv3_t col;
			(*ray_cnt)++;
			if (id >= 0) col = shade_whitted_hit(s_cam_pos, rd, t, id, n, 1, ray_cnt);
			else col = sample_sky(rd);
			row[x] = pack_rgb(col.x, col.y, col.z);
		}
	}
}
#endif

static inline float smin_poly(float a, float b, float k)
{
	float h = r_clamp01(0.5f + 0.5f * (b - a) / k);
	return b * (1.0f - h) + a * h - k * h * (1.0f - h);
}

static float sdf_meta(rv3_t p)
{
	float d = 1.0e5f;
	int i;
	for (i = 0; i < 5; i++)
	{
		float dx = p.x - s_meta[i].x;
		float dy = p.y - s_meta[i].y;
		float dz = p.z - s_meta[i].z;
		float sd = sqrtf(dx * dx + dy * dy + dz * dz) - 0.30f;
		d = (i == 0) ? sd : smin_poly(d, sd, 0.24f);
	}
	return d;
}

static void render_metaball(int rw, int rh, unsigned long *ray_cnt)
{
	float inv_h = 1.0f / (float)rh;
	float aspect = (float)rw * inv_h;
	float fov_scale = 0.85f;
	rv3_t bctr = { 0.0f, 0.08f, 0.0f };
	int y, x, s;

	for (y = 0; y < rh; y++)
	{
		float sy = (1.0f - 2.0f * ((float)y + 0.5f) * inv_h) * fov_scale;
		unsigned long *row = s_ray_buf + (y * rw);
		for (x = 0; x < rw; x++)
		{
			float sx = (2.0f * ((float)x + 0.5f) * inv_h - aspect) * fov_scale;
			rv3_t rd = rv_norm(rv_add(rv_add(s_cam_fwd, rv_mul(s_cam_right, sx)), rv_mul(s_cam_up, sy)));
			float tp = (rd.y < -1.0e-4f) ? ((-0.85f - s_cam_pos.y) / rd.y) : 1.0e20f;
			float t_enter = 0.0f;
			int hit = 0;
			rv3_t col;
			(*ray_cnt)++;

			if (hit_bsphere(s_cam_pos, rd, bctr, 1.65f * 1.65f, &t_enter) != 0)
			{
				float t = (t_enter > 0.1f) ? t_enter : 0.1f;
				for (s = 0; s < 18; s++)
				{
					rv3_t p = rv_add(s_cam_pos, rv_mul(rd, t));
					float d = sdf_meta(p);
					if (d < 0.018f) { hit = 1; break; }
					t += d;
					if ((t > 8.5f) || (t > tp)) break;
				}
				if (hit != 0)
				{
					rv3_t p = rv_add(s_cam_pos, rv_mul(rd, t));
					float e = 0.012f;
					float nx = sdf_meta((rv3_t){ p.x + e, p.y, p.z }) - sdf_meta((rv3_t){ p.x - e, p.y, p.z });
					float ny = sdf_meta((rv3_t){ p.x, p.y + e, p.z }) - sdf_meta((rv3_t){ p.x, p.y - e, p.z });
					float nz = sdf_meta((rv3_t){ p.x, p.y, p.z + e }) - sdf_meta((rv3_t){ p.x, p.y, p.z - e });
					rv3_t n = rv_norm((rv3_t){ nx, ny, nz });
					float ndv = r_clamp01(-rv_dot(rd, n));
					float f1 = 1.0f - ndv;
					float fres = f1 * f1 * f1;
					float ndl = r_clamp01(rv_dot(n, s_light_dir));
					rv3_t rdir = rv_sub(rd, rv_mul(n, 2.0f * rv_dot(rd, n)));
					rv3_t sky = sample_sky(rdir);
					float irid = 0.5f + 0.5f * sinf(p.y * 4.5f + fres * 4.0f + s_time);
					rv3_t tint = { 0.15f + 0.85f * irid, 0.72f - 0.30f * irid, 1.0f - 0.65f * irid };
					rv3_t h = rv_norm(rv_sub(s_light_dir, rd));
					float nh = r_clamp01(rv_dot(n, h));
					float s2 = nh * nh, s4 = s2 * s2, s8 = s4 * s4;
					float sp = s8 * s8 * s4;
					float rk = 0.55f * s_reflect + 0.35f * fres;
					if (rk > 0.92f) rk = 0.92f;
					col.x = tint.x * (0.20f + 0.80f * ndl) * (1.0f - rk) + sky.x * rk + sp;
					col.y = tint.y * (0.20f + 0.80f * ndl) * (1.0f - rk) + sky.y * rk + sp;
					col.z = tint.z * (0.24f + 0.76f * ndl) * (1.0f - rk) + sky.z * rk + sp;
				}
			}

			if (hit == 0)
			{
				if ((tp > 0.002f) && (tp < 30.0f))
				{
					rv3_t p = rv_add(s_cam_pos, rv_mul(rd, tp));
					rv3_t base = sample_checker_aa(p.x, p.z, tp);
					float sh = 1.0f;
					float fog = r_clamp01((tp - 6.0f) * 0.06f);
					if ((p.x * p.x + p.z * p.z) < 6.0f)
					{
						float dmin = sdf_meta((rv3_t){ p.x + s_light_dir.x * 0.8f, p.y + s_light_dir.y * 0.8f, p.z + s_light_dir.z * 0.8f });
						if (dmin < 0.75f) sh = 0.30f + 0.70f * r_clamp01(dmin / 0.75f);
					}
					col.x = base.x * sh * (1.0f - fog) + 0.06f * fog;
					col.y = base.y * sh * (1.0f - fog) + 0.09f * fog;
					col.z = base.z * sh * (1.0f - fog) + 0.16f * fog;
				}
				else
				{
					col = sample_sky(rd);
				}
			}
			row[x] = pack_rgb(col.x, col.y, col.z);
		}
	}
}

static float mandel_de(rv3_t pos, float *orbit_out)
{
	float zx = pos.x, zy = pos.y, zz = pos.z;
	float dr = 1.0f;
	float r = 0.0f;
	float trap = 1.0e5f;
	int i;

	for (i = 0; i < 6; i++)
	{
		float r2 = zx * zx + zy * zy + zz * zz;
		r = sqrtf(r2);
		if (r > 2.0f) break;
		if (r < 1.0e-5f) { r = 0.0f; break; }
		if (r < trap) trap = r;
		{
			float cth = zz / r;
			float theta, phi, r4, r7, r8, st;
			if (cth < -1.0f) cth = -1.0f;
			else if (cth > 1.0f) cth = 1.0f;
			theta = acosf(cth) * 8.0f;
			phi = atan2f(zy, zx) * 8.0f;
			r4 = r2 * r2;
			r7 = r4 * r2 * r;
			r8 = r4 * r4;
			dr = r7 * 8.0f * dr + 1.0f;
			st = sinf(theta);
			zx = r8 * st * cosf(phi) + pos.x;
			zy = r8 * st * sinf(phi) + pos.y;
			zz = r8 * cosf(theta) + pos.z;
		}
	}
	*orbit_out = trap;
	if (r <= 1.0e-5f) return 0.0f;
	return 0.5f * logf(r) * r / dr;
}

static void render_mandelbulb(int rw, int rh, unsigned long *ray_cnt)
{
	float inv_h = 1.0f / (float)rh;
	float aspect = (float)rw * inv_h;
	float fov_scale = 0.85f;
	rv3_t bctr = { 0.0f, 0.0f, 0.0f };
	int y, x, s = 0;

	for (y = 0; y < rh; y++)
	{
		float sy = (1.0f - 2.0f * ((float)y + 0.5f) * inv_h) * fov_scale;
		unsigned long *row = s_ray_buf + (y * rw);
		for (x = 0; x < rw; x++)
		{
			float sx = (2.0f * ((float)x + 0.5f) * inv_h - aspect) * fov_scale;
			rv3_t rd = rv_norm(rv_add(rv_add(s_cam_fwd, rv_mul(s_cam_right, sx)), rv_mul(s_cam_up, sy)));
			float t_enter = 0.0f;
			float t_hit = 0.0f;
			float trap = 0.0f;
			int hit = 0;
			rv3_t col;
			(*ray_cnt)++;

			s = 0;
			if (hit_bsphere(s_cam_pos, rd, bctr, 1.45f * 1.45f, &t_enter) != 0)
			{
				float t = (t_enter > 0.1f) ? t_enter : 0.1f;
				for (s = 0; s < 26; s++)
				{
					rv3_t p = rv_add(s_cam_pos, rv_mul(rd, t));
					float d = mandel_de(p, &trap);
					float eps = t * 0.006f;
					if (eps < 0.005f) eps = 0.005f;
					if (d < eps) { hit = 1; t_hit = t; break; }
					t += d;
					if (t > 6.0f) break;
				}
			}

			if (hit != 0)
			{
				rv3_t p = rv_add(s_cam_pos, rv_mul(rd, t_hit));
				float e = 0.006f;
				float dummy = 0.0f;
				float nx = mandel_de((rv3_t){ p.x + e, p.y, p.z }, &dummy) - mandel_de((rv3_t){ p.x - e, p.y, p.z }, &dummy);
				float ny = mandel_de((rv3_t){ p.x, p.y + e, p.z }, &dummy) - mandel_de((rv3_t){ p.x, p.y - e, p.z }, &dummy);
				float nz = mandel_de((rv3_t){ p.x, p.y, p.z + e }, &dummy) - mandel_de((rv3_t){ p.x, p.y, p.z - e }, &dummy);
				rv3_t n = rv_norm((rv3_t){ nx, ny, nz });
				float ndl = r_clamp01(rv_dot(n, s_light_dir));
				rv3_t h = rv_norm(rv_sub(s_light_dir, rd));
				float nh = r_clamp01(rv_dot(n, h));
				float s2 = nh * nh, s4 = s2 * s2, s8 = s4 * s4;
				float sp = s8 * s4 * 0.55f;
				float ao = 1.0f - ((float)s / 26.0f);
				float ot = r_clamp01(trap * 0.95f);
				float lum = (0.22f + 0.78f * ndl) * (0.40f + 0.60f * ao);
				/* Deep indigo -> electric cyan -> B&R orange -> bright white */
				float r = r_clamp01(0.14f + 1.35f * ot);
				float g = r_clamp01(0.16f + 0.95f * sinf(ot * 3.14f) + 0.20f * ao);
				float b = r_clamp01(0.92f - 0.80f * ot + 0.20f * ao);
				col.x = r * lum + sp;
				col.y = g * lum + sp * 0.92f;
				col.z = b * lum + sp * 0.80f;
			}
			else
			{
				float glow = (float)s / 26.0f;
				rv3_t sky = sample_sky(rd);
				col.x = sky.x + 0.22f * glow * glow;
				col.y = sky.y + 0.45f * glow * glow;
				col.z = sky.z + 0.82f * glow * glow;
			}
			row[x] = pack_rgb(col.x, col.y, col.z);
		}
	}
}

static void blit_upscaled_to_fb(unsigned long *fb, int rw, int rh)
{
	int scale = (rw == RAY_HI_W) ? 2 : 4;
	int y, x, sy;

	for (y = 0; y < rh; y++)
	{
		const unsigned long *src = s_ray_buf + (y * rw);
		unsigned long *dst0 = fb + ((RAY_VP_Y + (y * scale)) * PPC_LCD_W) + RAY_VP_X;
		if (scale == 2)
		{
			unsigned long *dst1 = dst0 + PPC_LCD_W;
			for (x = 0; x < rw; x++)
			{
				unsigned long c = src[x];
				int ox = x * 2;
				dst0[ox] = c;
				dst0[ox + 1] = c;
				dst1[ox] = c;
				dst1[ox + 1] = c;
			}
		}
		else
		{
			for (x = 0; x < rw; x++)
			{
				unsigned long c = src[x];
				int ox = x * 4;
				for (sy = 0; sy < 4; sy++)
				{
					unsigned long *d = dst0 + (sy * PPC_LCD_W) + ox;
					d[0] = c; d[1] = c; d[2] = c; d[3] = c;
				}
			}
		}
	}
}

static void draw_kv_line(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, const char *k, const char *v, unsigned long vcol)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, vcol);
}

void PpcAppRay_Init(void)
{
	s_scene = RAY_SCENE_WHITTED;
	s_auto_orbit = 1U;
	s_hi_res = 0U; /* 160x116 default for responsive realtime FPS */
	s_light_az = 48.0f;
	s_reflect = 0.68f;
	s_zoom = 3.55f;
	s_cam_yaw = 32.0f;
	s_cam_pitch = 20.0f;
	s_time = 0.0f;
	s_dragging = 0U;
	s_trace_us = 0UL;
	s_rays_per_frame = 0UL;
	s_mrays = 0.0f;
	s_last_tel_ms = 0UL;
	update_scene_state();
}

void PpcAppRay_Step(float dt)
{
	s_time += dt * 1.1f;
	if (s_auto_orbit != 0U)
	{
		s_cam_yaw += dt * 18.0f;
		if (s_cam_yaw >= 360.0f) s_cam_yaw -= 360.0f;
	}
}

void PpcAppRay_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	const ppc_touch_state_t *t = ctx->touch;
	unsigned long t0_us;
	unsigned long rays = 0UL;
	unsigned long now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
	int rw, rh;
	char buf[32];

	if (t != 0)
	{
		if (t->down == 0U)
		{
			s_dragging = 0U;
		}
		else if ((t->just_pressed != 0U) &&
			(PpcUi_HitTest(t, RAY_VP_X, RAY_VP_Y, RAY_VP_W, RAY_VP_H) != 0U))
		{
			s_dragging = 1U;
			s_auto_orbit = 0U;
			s_drag_x = t->x;
			s_drag_y = t->y;
		}
		else if (s_dragging != 0U)
		{
			signed short dx = (signed short)(t->x - s_drag_x);
			signed short dy = (signed short)(t->y - s_drag_y);
			s_drag_x = t->x;
			s_drag_y = t->y;
			s_cam_yaw -= (float)dx * 0.45f;
			s_cam_pitch += (float)dy * 0.35f;
			if (s_cam_pitch < 4.0f) s_cam_pitch = 4.0f;
			if (s_cam_pitch > 78.0f) s_cam_pitch = 78.0f;
		}
	}

	if (full_redraw != 0U)
	{
		if ((t != 0) && (t->just_pressed != 0U))
		{
			if (PpcUi_HitTest(t, 698, 110, 98, 42) != 0U) { s_scene = RAY_SCENE_WHITTED; s_hi_res = 0U; }
			else if (PpcUi_HitTest(t, 800, 110, 102, 42) != 0U) { s_scene = RAY_SCENE_META; s_hi_res = 0U; }
			else if (PpcUi_HitTest(t, 906, 110, 92, 42) != 0U) { s_scene = RAY_SCENE_MANDEL; s_hi_res = 0U; }
		}

		PpcUi_Card(ctx, 12, 68, 660, 520, "NEON RAY TRACER / 3D SDF (DRAG TO ORBIT)");
		PpcUi_Card(ctx, 684, 68, 328, 146, "SCENE & QUALITY");
		PpcUi_Card(ctx, 684, 226, 328, 196, "LIGHTING & OPTICS");
		PpcUi_Card(ctx, 684, 434, 328, 154, "RAY TELEMETRY");

		(void)PpcUi_Button(ctx, 698, 110, 98, 42, "WHITTED",
			(s_scene == RAY_SCENE_WHITTED) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI);
		(void)PpcUi_Button(ctx, 800, 110, 102, 42, "METABALL",
			(s_scene == RAY_SCENE_META) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI);
		(void)PpcUi_Button(ctx, 906, 110, 92, 42, "MANDEL",
			(s_scene == RAY_SCENE_MANDEL) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI);
		(void)PpcUi_Toggle(ctx, 698, 160, 146, 40, "ORBIT: ON", "ORBIT: OFF", &s_auto_orbit, PPC_COL_CYAN);
		(void)PpcUi_Toggle(ctx, 852, 160, 146, 40, "RES: 320", "RES: 160", &s_hi_res, PPC_COL_GREEN);

		snprintf(buf, sizeof(buf), "%d DEG", (int)(s_light_az + 0.5f));
		(void)PpcUi_Slider(ctx, 20, 698, 266, 300, 46, "LIGHT AZ", &s_light_az, 0.0f, 360.0f, buf, PPC_COL_YELLOW);
		snprintf(buf, sizeof(buf), "%d %%", (int)(s_reflect * 100.0f + 0.5f));
		(void)PpcUi_Slider(ctx, 21, 698, 318, 300, 46, "REFLECT", &s_reflect, 0.0f, 1.0f, buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%.2f", s_zoom);
		(void)PpcUi_Slider(ctx, 22, 698, 370, 300, 46, "ZOOM", &s_zoom, 1.8f, 5.5f, buf, PPC_COL_ORANGE);
	}

	rw = (s_hi_res != 0U) ? RAY_HI_W : RAY_LO_W;
	rh = (s_hi_res != 0U) ? RAY_HI_H : RAY_LO_H;

	update_scene_state();
	t0_us = PpcHalTouch_GetTicksUs();
	if (s_scene == RAY_SCENE_WHITTED)
	{
#if defined(__ARM_NEON)
		render_whitted_neon(rw, rh, &rays);
#else
		render_whitted_scalar(rw, rh, &rays);
#endif
	}
	else if (s_scene == RAY_SCENE_META)
	{
		render_metaball(rw, rh, &rays);
	}
	else
	{
		render_mandelbulb(rw, rh, &rays);
	}
	s_trace_us = PpcHalTouch_GetTicksUs() - t0_us;
	s_rays_per_frame = rays;
	s_mrays = (s_trace_us > 0UL) ? ((float)rays / (float)s_trace_us) : 0.0f;

	blit_upscaled_to_fb(ctx->fb, rw, rh);
	PpcHalDisp_AddDirtyRect(RAY_VP_X, RAY_VP_Y, RAY_VP_W, RAY_VP_H);

	if ((full_redraw != 0U) || (s_last_tel_ms == 0UL) || ((now_ms - s_last_tel_ms) >= 180UL))
	{
		s_last_tel_ms = now_ms;
		PpcUi_FillRect(ctx, 696, 470, 304, 110, PPC_COL_SURFACE);
#if defined(__ARM_NEON)
		draw_kv_line(ctx, 698, 474, 300, "ENGINE",
			(s_scene == RAY_SCENE_WHITTED) ? "NEON 4-WIDE" : "SDF MARCH",
			(s_scene == RAY_SCENE_WHITTED) ? PPC_COL_GREEN : PPC_COL_CYAN);
#else
		draw_kv_line(ctx, 698, 474, 300, "ENGINE", "SCALAR", PPC_COL_YELLOW);
#endif
		snprintf(buf, sizeof(buf), "%dx%d", rw, rh);
		draw_kv_line(ctx, 698, 496, 300, "RES", buf, PPC_COL_TEXT);
		snprintf(buf, sizeof(buf), "%lu", s_rays_per_frame);
		draw_kv_line(ctx, 698, 518, 300, "RAYS/F", buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%.1f ms", (float)s_trace_us * 0.001f);
		draw_kv_line(ctx, 698, 540, 300, "TRACE", buf, PPC_COL_ORANGE);
		snprintf(buf, sizeof(buf), "%.2f MR/s", s_mrays);
		draw_kv_line(ctx, 698, 562, 300, "RATE", buf, PPC_COL_GREEN);
		PpcHalDisp_AddDirtyRect(696, 470, 304, 110);
	}
}

void PpcAppRay_PublishTelemetry(void)
{
	gPpcUi.RayScene = s_scene;
	gPpcUi.RayTraceUs = s_trace_us;
	gPpcUi.RayMRays = s_mrays;
}
