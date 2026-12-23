#include <math.h>
#include <stdio.h>
#include <string.h>

#include "PpcDspFft.h"
#include "PpcUiFont.h"

#ifndef PPC_PI_F
#define PPC_PI_F 3.14159265358979323846f
#endif

static float s_hann[PPC_FFT_N];
static unsigned char s_bitrev[PPC_FFT_N];
static float s_tw_cos[PPC_FFT_HALF];
static float s_tw_sin[PPC_FFT_HALF];
static unsigned long s_inferno[256];

static float s_re[PPC_FFT_N];
static float s_im[PPC_FFT_N];
static float s_mag_db[PPC_FFT_HALF];
static unsigned char s_mag_u8[PPC_FFT_HALF];
static unsigned char s_peak_u8[PPC_FFT_HALF];
static unsigned char s_wf[PPC_WF_ROWS][PPC_FFT_HALF];
static unsigned int s_wf_head = 0U;

static float s_peak_hz = 0.0f;
static float s_peak_db = -56.0f;

static void build_inferno_lut(void)
{
	static const unsigned char stops[7][3] =
	{
		{   5,   7,  18 }, /* #050712 */
		{  40,  11,  84 }, /* #280B54 */
		{ 101,  21, 110 }, /* #65156E */
		{ 159,  42,  99 }, /* #9F2A63 */
		{ 212,  72,  66 }, /* #D44842 */
		{ 245, 125,  21 }, /* #F57D15 */
		{ 252, 255, 164 }  /* #FCFFA4 */
	};
	unsigned int i;

	for (i = 0U; i < 256U; i++)
	{
		float pos = ((float)i / 255.0f) * 6.0f;
		unsigned int seg = (unsigned int)pos;
		float t;
		unsigned long r;
		unsigned long g;
		unsigned long b;

		if (seg >= 6U)
		{
			seg = 5U;
			t = 1.0f;
		}
		else
		{
			t = pos - (float)seg;
		}
		r = (unsigned long)((float)stops[seg][0] + t * ((float)stops[seg + 1U][0] - (float)stops[seg][0]) + 0.5f);
		g = (unsigned long)((float)stops[seg][1] + t * ((float)stops[seg + 1U][1] - (float)stops[seg][1]) + 0.5f);
		b = (unsigned long)((float)stops[seg][2] + t * ((float)stops[seg + 1U][2] - (float)stops[seg][2]) + 0.5f);
		if (r > 255UL) r = 255UL;
		if (g > 255UL) g = 255UL;
		if (b > 255UL) b = 255UL;
		s_inferno[i] = 0xFF000000UL | (r << 16) | (g << 8) | b;
	}
}

void PpcDspFft_Init(void)
{
	unsigned int i;
	unsigned int b;

	for (i = 0U; i < PPC_FFT_N; i++)
	{
		unsigned int x = i;
		unsigned int rev = 0U;
		s_hann[i] = 0.5f * (1.0f - cosf((2.0f * PPC_PI_F * (float)i) / (float)(PPC_FFT_N - 1U)));
		for (b = 0U; b < 8U; b++)
		{
			rev = (rev << 1) | (x & 1U);
			x >>= 1;
		}
		s_bitrev[i] = (unsigned char)rev;
	}

	for (i = 0U; i < PPC_FFT_HALF; i++)
	{
		float ang = (-2.0f * PPC_PI_F * (float)i) / (float)PPC_FFT_N;
		s_tw_cos[i] = cosf(ang);
		s_tw_sin[i] = sinf(ang);
		s_mag_db[i] = -56.0f;
	}

	build_inferno_lut();
	memset(s_mag_u8, 0, sizeof(s_mag_u8));
	memset(s_peak_u8, 0, sizeof(s_peak_u8));
	memset(s_wf, 0, sizeof(s_wf));
	s_wf_head = 0U;
	s_peak_hz = 0.0f;
	s_peak_db = -56.0f;
}

void PpcDspFft_ComputeAndPush(const float *ring256, unsigned int head,
	float scale_full, unsigned char push_wf)
{
	float mean = 0.0f;
	float inv_ref;
	unsigned int i;
	unsigned int size;
	unsigned int best_bin = 1U;
	float best_db = -120.0f;

	if (ring256 == 0)
	{
		return;
	}

	for (i = 0U; i < PPC_FFT_N; i++)
	{
		mean += ring256[(head + i) & (PPC_FFT_N - 1U)];
	}
	mean *= (1.0f / (float)PPC_FFT_N);

	for (i = 0U; i < PPC_FFT_N; i++)
	{
		float sample = (ring256[(head + i) & (PPC_FFT_N - 1U)] - mean) * s_hann[i];
		unsigned int dst = (unsigned int)s_bitrev[i];
		s_re[dst] = sample;
		s_im[dst] = 0.0f;
	}

	/* 8-stage iterative radix-2 Cooley-Tukey FFT */
	for (size = 2U; size <= PPC_FFT_N; size <<= 1)
	{
		unsigned int half = size >> 1;
		unsigned int step = PPC_FFT_N / size;
		unsigned int base;
		for (base = 0U; base < PPC_FFT_N; base += size)
		{
			unsigned int k;
			for (k = 0U; k < half; k++)
			{
				unsigned int tw = k * step;
				unsigned int i1 = base + k;
				unsigned int i2 = i1 + half;
				float wr = s_tw_cos[tw];
				float wi = s_tw_sin[tw];
				float tr = wr * s_re[i2] - wi * s_im[i2];
				float ti = wr * s_im[i2] + wi * s_re[i2];
				s_re[i2] = s_re[i1] - tr;
				s_im[i2] = s_im[i1] - ti;
				s_re[i1] += tr;
				s_im[i1] += ti;
			}
		}
	}

	/* Hann coherent gain = 0.5 -> full-scale sine peak bin magnitude = 0.25 * N * scale_full */
	if (scale_full < 1.0f) scale_full = 1.0f;
	inv_ref = 1.0f / (scale_full * ((float)PPC_FFT_N * 0.25f));

	for (i = 0U; i < PPC_FFT_HALF; i++)
	{
		float mag = sqrtf((s_re[i] * s_re[i]) + (s_im[i] * s_im[i]));
		float db = 20.0f * log10f((mag * inv_ref) + 1.0e-6f);
		float norm;
		unsigned int val;

		if (db < -56.0f) db = -56.0f;
		if (db > 0.0f) db = 0.0f;
		s_mag_db[i] = db;

		norm = (db + 56.0f) * (255.0f / 56.0f);
		if (norm < 0.0f) norm = 0.0f;
		if (norm > 255.0f) norm = 255.0f;
		val = (unsigned int)(norm + 0.5f);

		s_mag_u8[i] = (unsigned char)((((unsigned int)s_mag_u8[i] * 1U) + (val * 3U)) >> 2);
		if (s_mag_u8[i] >= s_peak_u8[i])
		{
			s_peak_u8[i] = s_mag_u8[i];
		}
		else if (s_peak_u8[i] >= 2U)
		{
			s_peak_u8[i] = (unsigned char)(s_peak_u8[i] - 2U);
		}
		else
		{
			s_peak_u8[i] = 0U;
		}

		if ((i >= 1U) && (db > best_db))
		{
			best_db = db;
			best_bin = i;
		}
	}

	/* Suppress DC bin 0 residual after mean subtraction */
	s_mag_db[0] = -56.0f;
	s_mag_u8[0] = 0U;
	s_peak_u8[0] = 0U;

	s_peak_hz = ((float)best_bin * PPC_FFT_FS_HZ) / (float)PPC_FFT_N;
	s_peak_db = best_db;

	if (push_wf != 0U)
	{
		memcpy(s_wf[s_wf_head], s_mag_u8, PPC_FFT_HALF);
		s_wf_head = (s_wf_head + 1U) % PPC_WF_ROWS;
	}
}

const unsigned char *PpcDspFft_GetSpectrum(void)
{
	return s_mag_u8;
}

const unsigned char *PpcDspFft_GetPeaks(void)
{
	return s_peak_u8;
}

const float *PpcDspFft_GetMagDb(void)
{
	return s_mag_db;
}

float PpcDspFft_GetPeakHz(void)
{
	return s_peak_hz;
}

float PpcDspFft_GetPeakDb(void)
{
	return s_peak_db;
}

float PpcDspFft_GetBinDb(unsigned int bin)
{
	if (bin >= PPC_FFT_HALF)
	{
		return -56.0f;
	}
	return s_mag_db[bin];
}

const unsigned char *PpcDspFft_GetWaterfallRow(unsigned int age_0_newest)
{
	unsigned int idx;
	if (age_0_newest >= PPC_WF_ROWS)
	{
		age_0_newest = PPC_WF_ROWS - 1U;
	}
	idx = (s_wf_head + PPC_WF_ROWS - 1U - age_0_newest) % PPC_WF_ROWS;
	return s_wf[idx];
}

unsigned long PpcDspFft_InfernoColor(unsigned char v)
{
	return s_inferno[v];
}

void PpcUi_RenderFftWaterfall(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long spec_h, signed long wf_h,
	unsigned int *cursor_bin, unsigned char draw_axis_labels)
{
	static signed long s_cached_w = 0;
	static unsigned char s_x_to_bin[1024];
	signed long wf_y = y + spec_h + 6;
	signed long total_h = spec_h + 6 + wf_h;
	signed long px;
	signed long py;
	signed long cursor_x = -1;
	unsigned int cbin = (cursor_bin != 0) ? *cursor_bin : 0U;
	unsigned int i;

	if ((w <= 16) || (spec_h <= 16) || (wf_h <= 16))
	{
		return;
	}
	if (w > 1024) w = 1024;

	if (s_cached_w != w)
	{
		/* Map pixels across bins 1..127 to exclude DC residual edge */
		for (px = 0; px < w; px++)
		{
			unsigned long bin = 1UL + (((unsigned long)px * (unsigned long)(PPC_FFT_HALF - 2U)) /
				(unsigned long)(w - 1));
			if (bin >= PPC_FFT_HALF) bin = PPC_FFT_HALF - 1U;
			s_x_to_bin[px] = (unsigned char)bin;
		}
		s_cached_w = w;
	}

	/* Handle touch selection anywhere across spectrum or waterfall */
	if ((ctx->touch != 0) && (ctx->touch->down != 0U) && (cursor_bin != 0) &&
		(PpcUi_HitTest(ctx->touch, x, y, w, total_h) != 0U))
	{
		signed long rx = ctx->touch->x - x;
		unsigned int nb;
		if (rx < 0) rx = 0;
		if (rx >= w) rx = w - 1;
		nb = 1U + (unsigned int)(((unsigned long)rx * (unsigned long)(PPC_FFT_HALF - 2U)) / (unsigned long)(w - 1));
		if (nb < 1U) nb = 1U;
		if (nb >= PPC_FFT_HALF) nb = PPC_FFT_HALF - 1U;
		*cursor_bin = nb;
		cbin = nb;
	}

	if ((cbin >= 1U) && (cbin < PPC_FFT_HALF))
	{
		cursor_x = x + (signed long)(((unsigned long)(cbin - 1U) * (unsigned long)(w - 1)) / (unsigned long)(PPC_FFT_HALF - 2U));
	}

	/* 1. Spectrum strip */
	PpcUi_FillRect(ctx, x, y, w, spec_h, PPC_COL_BG);
	PpcUi_DrawRect(ctx, x, y, w, spec_h, 1, PPC_COL_BORDER);
	for (i = 1U; i < 4U; i++)
	{
		signed long gy = y + ((spec_h * (signed long)i) / 4);
		PpcUi_FillRect(ctx, x + 1, gy, w - 2, 1, 0xFF1A222CUL);
	}
	for (i = 1U; i < 5U; i++)
	{
		signed long gx = x + ((w * (signed long)i) / 5);
		PpcUi_FillRect(ctx, gx, y + 1, 1, spec_h - 2, 0xFF1A222CUL);
	}

	{
		signed long plot_h = spec_h - 4;
		signed long base_y = y + spec_h - 2;
		signed long prev_py = base_y;

		for (px = 1; px < (w - 1); px++)
		{
			unsigned int bin = (unsigned int)s_x_to_bin[px];
			unsigned char v = s_mag_u8[bin];
			unsigned char pk = s_peak_u8[bin];
			signed long bh = ((signed long)v * plot_h) / 255;
			signed long ph = ((signed long)pk * plot_h) / 255;
			unsigned long col = (v >= 200U) ? PPC_COL_ORANGE : ((v >= 130U) ? s_inferno[v] : PPC_COL_CYAN);
			signed long top_y = base_y - bh;
			signed long pk_y = base_y - ph;
			signed long sx = x + px;

			if (bh > 0)
			{
				PpcUi_FillRect(ctx, sx, top_y, 1, bh, col);
			}
			if ((pk_y >= (y + 1)) && (pk_y < (y + spec_h - 1)))
			{
				ctx->fb[((unsigned long)pk_y * ctx->w) + (unsigned long)sx] = PPC_COL_YELLOW;
			}
			if ((px > 1) && (top_y != prev_py))
			{
				signed long ya = (top_y < prev_py) ? top_y : prev_py;
				signed long yb = (top_y > prev_py) ? top_y : prev_py;
				if (ya < (y + 1)) ya = y + 1;
				if (yb >= (y + spec_h - 1)) yb = y + spec_h - 2;
				for (py = ya; py <= yb; py++)
				{
					ctx->fb[((unsigned long)py * ctx->w) + (unsigned long)sx] = col;
				}
			}
			prev_py = top_y;
		}
	}

	/* 2. Inferno waterfall spectrogram (newest row at top) */
	PpcUi_DrawRect(ctx, x, wf_y, w, wf_h, 1, PPC_COL_BORDER);
	{
		signed long inner_w = w - 2;
		signed long inner_h = wf_h - 2;
		for (py = 0; py < inner_h; py++)
		{
			unsigned int age = (unsigned int)(((unsigned long)py * (unsigned long)(PPC_WF_ROWS - 1U)) /
				(unsigned long)(inner_h > 1 ? inner_h - 1 : 1));
			const unsigned char *wrow = PpcDspFft_GetWaterfallRow(age);
			unsigned long *dst = ctx->fb + ((unsigned long)(wf_y + 1 + py) * ctx->w) + (unsigned long)(x + 1);
			for (px = 0; px < inner_w; px++)
			{
				dst[(unsigned long)px] = s_inferno[wrow[s_x_to_bin[px]]];
			}
		}
	}

	/* 3. Vertical cursor line across spectrum and waterfall */
	if ((cursor_x >= (x + 1)) && (cursor_x < (x + w - 1)))
	{
		PpcUi_FillRect(ctx, cursor_x, y + 1, 1, spec_h - 2, PPC_COL_WHITE);
		PpcUi_FillRect(ctx, cursor_x, wf_y + 1, 1, wf_h - 2, PPC_COL_WHITE);
	}

	/* 4. Frequency ticks along bottom (only needed on full redraw) */
	if (draw_axis_labels != 0U)
	{
		static const char *const s_hz_lbl[6] = { "0 Hz", "10", "20", "30", "40", "50 Hz" };
		for (i = 0U; i < 6U; i++)
		{
			signed long tx = x + ((w * (signed long)i) / 5);
			unsigned long tw = PpcUiFont_MeasureWidth(s_hz_lbl[i], 1UL);
			if (i == 0U)
			{
				PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, tx + 2, wf_y + wf_h + 3, s_hz_lbl[i], 1UL, PPC_COL_MUTED);
			}
			else if (i == 5U)
			{
				PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, tx - (signed long)tw - 2, wf_y + wf_h + 3, s_hz_lbl[i], 1UL, PPC_COL_MUTED);
			}
			else
			{
				PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, tx - (signed long)(tw / 2UL), wf_y + wf_h + 3, s_hz_lbl[i], 1UL, PPC_COL_MUTED);
			}
		}
	}
}
