#include <math.h>
#include <stdio.h>
#include <string.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiFont.h"
#include "PpcUiWidgets.h"
#include "PpcAiDiag.h"
#include "PpcAiDiagWeights.h"

static float s_probs[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
static unsigned int s_pred_class = 0U;
static unsigned int s_anomaly_pct = 0U;
static unsigned long s_infer_us = 0UL;

static const char *const s_cls_names[4] =
{
	"NORMAL",
	"SWEEP/IMB",
	"BEARING",
	"CAVIT/NS"
};

static const char *const s_cls_short[4] =
{
	"NORM",
	"SWP",
	"BRG",
	"CAV"
};

static const unsigned long s_cls_cols[4] =
{
	PPC_COL_GREEN,
	PPC_COL_YELLOW,
	PPC_COL_RED,
	PPC_COL_ORANGE
};

void PpcAiDiag_Init(void)
{
	s_probs[0] = 1.0f;
	s_probs[1] = 0.0f;
	s_probs[2] = 0.0f;
	s_probs[3] = 0.0f;
	s_pred_class = 0U;
	s_anomaly_pct = 0U;
	s_infer_us = 0UL;
}

void PpcAiDiag_Infer(const float *mag_db_128, float peak_hz)
{
	float feat[35];
	float h1[24];
	float h2[16];
	float logits[4];
	float ae_h[8];
	float max_l;
	float sum_e;
	float energy_mean = 0.0f;
	float peak_val = 0.0f;
	float mse = 0.0f;
	float anom_f;
	unsigned long t0;
	unsigned int i, j;

	if (mag_db_128 == 0)
	{
		return;
	}
	t0 = PpcHalTouch_GetTicksUs();

	/* Exact 35-feature extraction matching scratch/train_ai_diag.py */
	for (i = 0U; i < 32U; i++)
	{
		float acc = 0.0f;
		for (j = 0U; j < 4U; j++)
		{
			unsigned int idx = (i * 4U) + j;
			float v = (idx == 0U) ? 0.0f : ((mag_db_128[idx] + 56.0f) * (1.0f / 56.0f));
			if (v < 0.0f) v = 0.0f;
			if (v > 1.0f) v = 1.0f;
			acc += v;
			if (idx >= 1U)
			{
				energy_mean += v;
				if (v > peak_val) peak_val = v;
			}
		}
		feat[i] = acc * 0.25f;
	}
	energy_mean *= (1.0f / 127.0f);
	feat[32] = peak_hz * (1.0f / 50.0f);
	if (feat[32] < 0.0f) feat[32] = 0.0f;
	if (feat[32] > 1.0f) feat[32] = 1.0f;
	feat[33] = energy_mean;
	feat[34] = peak_val - energy_mean;
	if (feat[34] < 0.0f) feat[34] = 0.0f;
	if (feat[34] > 1.0f) feat[34] = 1.0f;

	/* Classifier MLP: 35 -> 24 (ReLU) -> 16 (ReLU) -> 4 (Softmax) */
	for (j = 0U; j < 24U; j++)
	{
		float sum = s_ai_b1[j];
		for (i = 0U; i < 35U; i++)
		{
			sum += feat[i] * s_ai_w1[(i * 24U) + j];
		}
		h1[j] = (sum > 0.0f) ? sum : 0.0f;
	}
	for (j = 0U; j < 16U; j++)
	{
		float sum = s_ai_b2[j];
		for (i = 0U; i < 24U; i++)
		{
			sum += h1[i] * s_ai_w2[(i * 16U) + j];
		}
		h2[j] = (sum > 0.0f) ? sum : 0.0f;
	}
	max_l = -1.0e20f;
	for (j = 0U; j < 4U; j++)
	{
		float sum = s_ai_b3[j];
		for (i = 0U; i < 16U; i++)
		{
			sum += h2[i] * s_ai_w3[(i * 4U) + j];
		}
		logits[j] = sum;
		if (sum > max_l) max_l = sum;
	}
	sum_e = 0.0f;
	for (j = 0U; j < 4U; j++)
	{
		s_probs[j] = expf(logits[j] - max_l);
		sum_e += s_probs[j];
	}
	s_pred_class = 0U;
	for (j = 0U; j < 4U; j++)
	{
		s_probs[j] /= (sum_e > 1.0e-8f) ? sum_e : 1.0f;
		if (s_probs[j] > s_probs[s_pred_class])
		{
			s_pred_class = j;
		}
	}

	/* Anomaly Autoencoder: 35 -> 8 (ReLU) -> 35 (Sigmoid) */
	for (j = 0U; j < 8U; j++)
	{
		float sum = s_ae_b1[j];
		for (i = 0U; i < 35U; i++)
		{
			sum += feat[i] * s_ae_w1[(i * 8U) + j];
		}
		ae_h[j] = (sum > 0.0f) ? sum : 0.0f;
	}
	for (j = 0U; j < 35U; j++)
	{
		float sum = s_ae_b2[j];
		float recon;
		float diff;
		for (i = 0U; i < 8U; i++)
		{
			sum += ae_h[i] * s_ae_w2[(i * 35U) + j];
		}
		if (sum < -20.0f) sum = -20.0f;
		if (sum >  20.0f) sum =  20.0f;
		recon = 1.0f / (1.0f + expf(-sum));
		diff = recon - feat[j];
		mse += diff * diff;
	}
	mse *= (1.0f / 35.0f);
	anom_f = (mse - PPC_AI_AE_BASE_MSE) * PPC_AI_AE_PCT_SCALE;
	if (anom_f < 0.0f) anom_f = 0.0f;
	if (anom_f > 100.0f) anom_f = 100.0f;
	s_anomaly_pct = (unsigned int)(anom_f + 0.5f);

	s_infer_us = PpcHalTouch_GetTicksUs() - t0;
}

unsigned int PpcAiDiag_GetClass(void)
{
	return s_pred_class;
}

const char *PpcAiDiag_GetClassName(unsigned int cls)
{
	if (cls >= 4U) return "UNKNOWN";
	return s_cls_names[cls];
}

float PpcAiDiag_GetProb(unsigned int cls)
{
	if (cls >= 4U) return 0.0f;
	return s_probs[cls];
}

unsigned int PpcAiDiag_GetAnomalyPct(void)
{
	return s_anomaly_pct;
}

unsigned long PpcAiDiag_GetInferUs(void)
{
	return s_infer_us;
}

void PpcAiDiag_RenderPanel(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned char full_redraw)
{
	unsigned long pred_col = s_cls_cols[s_pred_class & 3U];
	unsigned long anom_col = (s_anomaly_pct >= 60U) ? PPC_COL_RED :
		((s_anomaly_pct >= 30U) ? PPC_COL_YELLOW : PPC_COL_GREEN);
	signed long ix = x + 14;
	signed long iw = w - 28;
	char buf[40];
	unsigned int c;

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, x, y, w, h, "EDGE AI DIAG (NN)");
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, ix, y + h - 22,
			"1.9K PARAMS  ON-PLC MLP+AE", 1UL, PPC_COL_MUTED);
	}
	else
	{
		PpcUi_FillRect(ctx, x + 8, y + 38, w - 16, h - 66, PPC_COL_SURFACE);
		PpcHalDisp_AddDirtyRect(x + 8, y + 38, w - 16, h - 66);
	}

	/* Predicted class pill */
	PpcUi_FillRoundRect(ctx, ix, y + 44, iw, 36, 6,
		(s_pred_class == 0U) ? 0xFF132D22UL : ((s_pred_class == 1U) ? 0xFF33290EUL : 0xFF3A1A1AUL));
	PpcUi_DrawRoundRect(ctx, ix, y + 44, iw, 36, 6, pred_col);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, ix, y + 44, iw, 36,
		s_cls_names[s_pred_class & 3U], 2UL, pred_col);

	/* Anomaly score meter */
	snprintf(buf, sizeof(buf), "ANOMALY %u%%", s_anomaly_pct);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, ix, y + 92, buf, 2UL, anom_col);
	PpcUi_FillRoundRect(ctx, ix, y + 114, iw, 16, 4, PPC_COL_BG);
	PpcUi_DrawRoundRect(ctx, ix, y + 114, iw, 16, 4, PPC_COL_BORDER);
	if (s_anomaly_pct > 2U)
	{
		signed long bw = ((signed long)s_anomaly_pct * (iw - 4)) / 100;
		if (bw > 2)
		{
			PpcUi_FillRoundRect(ctx, ix + 2, y + 116, bw, 12, 3, anom_col);
		}
	}

	/* 4 class probability bars */
	for (c = 0U; c < 4U; c++)
	{
		signed long ry = y + 144 + ((signed long)c * 32);
		unsigned int pct = (unsigned int)(s_probs[c] * 100.0f + 0.5f);
		signed long bx = ix + 56;
		signed long bw_max = iw - 108;
		signed long bw = ((signed long)pct * bw_max) / 100;

		if (pct > 100U) pct = 100U;
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, ix, ry + 2, s_cls_short[c], 2UL,
			(c == s_pred_class) ? s_cls_cols[c] : PPC_COL_MUTED);
		PpcUi_FillRect(ctx, bx, ry + 2, bw_max, 16, PPC_COL_BG);
		PpcUi_DrawRect(ctx, bx, ry + 2, bw_max, 16, 1, PPC_COL_BORDER);
		if (bw > 2)
		{
			PpcUi_FillRect(ctx, bx + 1, ry + 3, bw - 2, 14, s_cls_cols[c]);
		}
		snprintf(buf, sizeof(buf), "%u%%", pct);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, bx + bw_max + 6, ry + 2, buf, 2UL,
			(c == s_pred_class) ? PPC_COL_TEXT : PPC_COL_MUTED);
	}
}
