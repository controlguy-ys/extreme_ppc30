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
#include "PpcDspFft.h"
#include "PpcAiDiag.h"
#include "PpcAppTwin3D.h"
#include "PpcAppCtrlLab.h"
#include "PpcAppFluid.h"
#include "PpcAppRay.h"
#include "PpcAppLinux.h"
#include "PpcAppDos.h"
#include "PpcWebMirror.h"
#include "PpcUiSampleApp.h"
#include "DoomGenericBr.h"
#include "DoomDisplay4PPC30.h"

#ifndef PPC_PI_F
#define PPC_PI_F 3.14159265358979323846f
#endif

enum
{
	BUF_LEN = PPC_FFT_N,
	TREND_LEN = 160U
};

static unsigned short s_active_screen = PPC_SCREEN_MONITOR;
static unsigned short s_prev_screen = 255U;
static signed short s_active_slider = 0;

/* Simulated process plant state */
static unsigned char s_motor_run = 1U;
static unsigned char s_cooling_on = 1U;
static unsigned char s_fault_active = 0U;
static unsigned char s_scope_paused = 0U;
static unsigned char s_scope_ch2 = 1U;
static unsigned short s_scope_mode = 1U; /* 0=PID, 1=CHIRP, 2=RESON, 3=NOISE */
static unsigned int s_cursor_bin = 36U;

static float s_target_rpm = 1800.0f;
static float s_actual_rpm = 0.0f;
static float s_rpm_vel = 0.0f;
static float s_temp_c = 28.0f;
static float s_pid_kp = 2.4f;
static float s_load_pct = 38.0f;

static float s_buf_ch1[BUF_LEN];
static float s_buf_ch2[BUF_LEN];
static unsigned int s_buf_head = 0U;

/* Dedicated slow trend ring (20 Hz) for MONITOR LIVE TREND */
static float s_trend_rpm[TREND_LEN];
static float s_trend_temp[TREND_LEN];
static unsigned int s_trend_head = 0U;

static unsigned long s_tick = 0UL;
static unsigned long s_sim_phase = 0UL;
static float s_chirp_rad = 0.0f;
static float s_chirp_sweep = 0.0f;
static unsigned long s_lfsr = 0xACE1CAFEUL;
static unsigned long s_frame_counter = 0UL;
static unsigned long s_fps_window_ms = 0UL;
static unsigned long s_fps_frames = 0UL;
static unsigned short s_fps = 0U;
static unsigned long s_last_frame_us = 0UL;
static unsigned long s_doom_prev_wait_ms = 0UL;
static unsigned int s_frame_accum = 0U;
static unsigned char s_breather_skip = 0U;
static unsigned char s_full_redraw = 1U;
static unsigned char s_fft_updated = 1U;
static unsigned char s_prev_direct_fb = 255U;

static unsigned long next_rand(void)
{
	unsigned long lsb = s_lfsr & 1UL;
	s_lfsr >>= 1;
	if (lsb != 0UL)
	{
		s_lfsr ^= 0xB400B5D1UL;
	}
	return s_lfsr;
}

static void eval_signal_sample(float *out1, float *out2)
{
	float sig1;
	float sig2;

	if (s_scope_mode == 0U)
	{
		sig1 = s_actual_rpm + (float)(((signed long)(next_rand() % 41UL)) - 20);
		sig2 = s_temp_c;
	}
	else if (s_scope_mode == 1U)
	{
		float f_hz;
		float amp = 1150.0f * (0.45f + (s_load_pct * 0.0055f));
		s_chirp_sweep += 0.0035f;
		f_hz = 19.0f + (15.0f * sinf(s_chirp_sweep));
		s_chirp_rad += (2.0f * PPC_PI_F * f_hz) * 0.01f;
		if (s_chirp_rad > (2.0f * PPC_PI_F)) s_chirp_rad -= (2.0f * PPC_PI_F);
		sig1 = 1500.0f + (sinf(s_chirp_rad) * amp);
		sig2 = 60.0f + (cosf(s_chirp_rad) * 40.0f);
	}
	else if (s_scope_mode == 2U)
	{
		float t = (float)s_sim_phase * 0.01f;
		float s1 = 0.50f * sinf(2.0f * PPC_PI_F * 8.0f * t);
		float s2 = 0.35f * sinf(2.0f * PPC_PI_F * 23.0f * t);
		float s3 = 0.25f * sinf(2.0f * PPC_PI_F * 37.0f * t);
		sig1 = 1500.0f + ((s1 + s2 + s3) * 1150.0f);
		sig2 = 60.0f + ((s1 - s2) * 42.0f);
	}
	else
	{
		float t = (float)s_sim_phase * 0.01f;
		float s = sinf(2.0f * PPC_PI_F * 14.0f * t);
		float n1 = (float)(((signed long)(next_rand() % 1001UL)) - 500) * 1.4f;
		float n2 = (float)(((signed long)(next_rand() % 1001UL)) - 500) * 0.06f;
		sig1 = 1500.0f + (s * 700.0f) + n1;
		sig2 = 60.0f + n2 + (cosf(2.0f * PPC_PI_F * 29.0f * t) * 20.0f);
	}

	if (sig1 < 0.0f) sig1 = 0.0f;
	if (sig1 > 3000.0f) sig1 = 3000.0f;
	if (sig2 < 0.0f) sig2 = 0.0f;
	if (sig2 > 120.0f) sig2 = 120.0f;
	*out1 = sig1;
	*out2 = sig2;
}

static void step_simulation(void)
{
	const float dt = 0.01f;
	float setp = (s_motor_run != 0U && s_fault_active == 0U) ? s_target_rpm : 0.0f;
	float err = setp - s_actual_rpm;
	float load_drag = s_load_pct * 12.0f;
	float accel = (err * s_pid_kp * 6.0f) - (s_rpm_vel * 3.8f) - ((s_actual_rpm > 10.0f) ? load_drag : 0.0f);
	float heat_in;
	float cool_out;

	s_sim_phase++;
	s_rpm_vel += accel * dt;
	s_actual_rpm += s_rpm_vel * dt;
	if (s_actual_rpm < 0.0f) { s_actual_rpm = 0.0f; s_rpm_vel = 0.0f; }
	if (s_actual_rpm > 3000.0f) { s_actual_rpm = 3000.0f; s_rpm_vel = 0.0f; }

	heat_in = 24.0f + (s_actual_rpm * 0.022f) + (s_load_pct * 0.35f) + (s_fault_active ? 28.0f : 0.0f);
	cool_out = (s_cooling_on != 0U) ? ((s_temp_c - 22.0f) * 0.25f) : ((s_temp_c - 22.0f) * 0.06f);
	s_temp_c += (heat_in - 24.0f) * 0.008f - cool_out * 0.05f;
	if (s_temp_c < 20.0f) s_temp_c = 20.0f;
	if (s_temp_c > 120.0f) s_temp_c = 120.0f;

	if ((s_tick % 5UL) == 0UL)
	{
		s_trend_rpm[s_trend_head] = s_actual_rpm;
		s_trend_temp[s_trend_head] = s_temp_c;
		s_trend_head = (s_trend_head + 1U) % TREND_LEN;
	}

	if (s_scope_paused == 0U)
	{
		float sig1, sig2;
		eval_signal_sample(&sig1, &sig2);
		s_buf_ch1[s_buf_head] = sig1;
		s_buf_ch2[s_buf_head] = sig2;
		s_buf_head = (s_buf_head + 1U) & (BUF_LEN - 1U);

		if ((s_tick & 3UL) == 0UL)
		{
			PpcDspFft_ComputeAndPush(s_buf_ch1, s_buf_head, 1200.0f, 1U);
			PpcAiDiag_Infer(PpcDspFft_GetMagDb(), PpcDspFft_GetPeakHz());
			s_fft_updated = 1U;
		}
	}
}

static void draw_kv_row(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, const char *key, const char *val, unsigned long val_col)
{
	unsigned long vw = PpcUiFont_MeasureWidth(val, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, key, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, val, 2UL, val_col);
}

static void draw_kv_val_only(ppc_ui_ctx_t *ctx, signed long right_x, signed long y,
	const char *val, unsigned long val_col)
{
	unsigned long vw = PpcUiFont_MeasureWidth(val, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, right_x - (signed long)vw, y, val, 2UL, val_col);
}

static void render_monitor_screen(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	char b1[32], b2[32], b3[32];
	unsigned long temp_col = (s_temp_c >= 90.0f) ? PPC_COL_RED :
		((s_temp_c >= 70.0f) ? PPC_COL_YELLOW : PPC_COL_GREEN);

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 68, 332, 248, "SPINDLE SPEED");
		PpcUi_Card(ctx, 12, 328, 332, 260, "THERMAL ZONE");
		PpcUi_Card(ctx, 356, 68, 348, 248, "LIVE TREND");

		PpcUi_Card(ctx, 356, 328, 348, 260, "SETPOINTS");
		snprintf(b1, sizeof(b1), "%d RPM", (int)(s_target_rpm + 0.5f));
		(void)PpcUi_Slider(ctx, 1, 372, 376, 316, 56, "TARGET", &s_target_rpm, 0.0f, 3000.0f, b1, PPC_COL_CYAN);
		snprintf(b2, sizeof(b2), "%.1f", s_pid_kp);
		(void)PpcUi_Slider(ctx, 2, 372, 444, 316, 56, "PID KP", &s_pid_kp, 0.2f, 5.0f, b2, PPC_COL_ORANGE);
		snprintf(b3, sizeof(b3), "%d %%", (int)(s_load_pct + 0.5f));
		(void)PpcUi_Slider(ctx, 3, 372, 512, 316, 56, "LOAD", &s_load_pct, 0.0f, 100.0f, b3, PPC_COL_YELLOW);

		PpcUi_Card(ctx, 716, 68, 296, 268, "CONTROL");
		(void)PpcUi_Toggle(ctx, 732, 110, 264, 52, "MOTOR: RUN", "MOTOR: STOP", &s_motor_run, PPC_COL_GREEN);
		(void)PpcUi_Toggle(ctx, 732, 172, 264, 48, "COOL: ON", "COOL: OFF", &s_cooling_on, PPC_COL_CYAN);
		if (PpcUi_Button(ctx, 732, 230, 128, 46, "FAULT", PPC_COL_RED) != 0U) s_fault_active = 1U;
		if (PpcUi_Button(ctx, 868, 230, 128, 46, "RESET", PPC_COL_ORANGE) != 0U) s_fault_active = 0U;
		{
			unsigned long st_bg = (s_fault_active != 0U) ? 0xFF3A1A1AUL :
				((s_motor_run != 0U) ? 0xFF132D22UL : PPC_COL_SURFACE2);
			unsigned long st_col = (s_fault_active != 0U) ? PPC_COL_RED :
				((s_motor_run != 0U) ? PPC_COL_GREEN : PPC_COL_MUTED);
			const char *st_txt = (s_fault_active != 0U) ? "FAULT LATCHED" :
				((s_motor_run != 0U) ? "RUNNING" : "STANDBY");
			PpcUi_FillRoundRect(ctx, 732, 286, 264, 36, 6, st_bg);
			PpcUi_DrawRoundRect(ctx, 732, 286, 264, 36, 6, st_col);
			PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 732, 286, 264, 36, st_txt, 2UL, st_col);
		}

		PpcUi_Card(ctx, 716, 348, 296, 240, "SYSTEM");
		draw_kv_row(ctx, 732, 390, 264, "FB",
			PpcHalDisp_IsDirectFbActive() ? "DIRECT HW" : "VISAPI",
			PpcHalDisp_IsDirectFbActive() ? PPC_COL_GREEN : PPC_COL_YELLOW);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 416, "DIRTY", 2UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 442, "BLIT", 2UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 468, "WEB", 2UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 494, "FRAME", 2UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 520, "TOUCH", 2UL, PPC_COL_MUTED);
		PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 732, 546, "CPU", 2UL, PPC_COL_MUTED);
	}
	else
	{
		PpcUi_FillRect(ctx, 86, 120, 184, 174, PPC_COL_SURFACE);
		PpcUi_FillRect(ctx, 86, 380, 184, 174, PPC_COL_SURFACE);
		PpcUi_FillRect(ctx, 846, 412, 154, 150, PPC_COL_SURFACE);
		PpcHalDisp_AddDirtyRect(86, 120, 184, 174);
		PpcHalDisp_AddDirtyRect(86, 380, 184, 174);
		PpcHalDisp_AddDirtyRect(370, 112, 320, 190);
		PpcHalDisp_AddDirtyRect(846, 412, 154, 150);
	}

	snprintf(b1, sizeof(b1), "%d", (int)(s_actual_rpm + 0.5f));
	PpcUi_ArcGauge(ctx, 178, 206, 78, 16, s_actual_rpm, 0.0f, 3000.0f, s_target_rpm,
		(s_fault_active != 0U) ? PPC_COL_RED : PPC_COL_CYAN, b1, "RPM");
	snprintf(b2, sizeof(b2), "%.1f", s_temp_c);
	PpcUi_ArcGauge(ctx, 178, 466, 78, 16, s_temp_c, 0.0f, 120.0f, 85.0f, temp_col, b2, "C");

	PpcUi_Scope(ctx, 370, 112, 320, 190, s_trend_rpm, s_trend_temp, TREND_LEN, s_trend_head,
		0.0f, 3000.0f, 0.0f, 120.0f, PPC_COL_CYAN, PPC_COL_YELLOW, 1U, "RPM", "TEMP");

	snprintf(b1, sizeof(b1), "%u %%", (unsigned int)PpcHalDisp_GetLastDirtyPct());
	draw_kv_val_only(ctx, 996, 416, b1, PPC_COL_CYAN);
	snprintf(b1, sizeof(b1), "%lu.%lu ms",
		PpcHalDisp_GetLastBlitUs() / 1000UL, (PpcHalDisp_GetLastBlitUs() % 1000UL) / 100UL);
	draw_kv_val_only(ctx, 996, 442, b1, PPC_COL_CYAN);
	draw_kv_val_only(ctx, 996, 468, PpcWebMirror_IsClientActive() ? ":8080 ON" : ":8080 RDY",
		PpcWebMirror_IsClientActive() ? PPC_COL_CYAN : PPC_COL_TEXT);
	snprintf(b2, sizeof(b2), "#%lu", s_frame_counter);
	draw_kv_val_only(ctx, 996, 494, b2, PPC_COL_TEXT);
	if ((ctx->touch != 0) && (ctx->touch->down != 0U))
	{
		snprintf(b3, sizeof(b3), "%d,%d", (int)ctx->touch->x, (int)ctx->touch->y);
		draw_kv_val_only(ctx, 996, 520, b3, PPC_COL_ORANGE);
	}
	else
	{
		draw_kv_val_only(ctx, 996, 520, "IDLE", PPC_COL_MUTED);
	}
	draw_kv_val_only(ctx, 996, 546,
		PpcHalDisp_IsArsim() ? "ARSIM" : "AM335x", PPC_COL_ORANGE);
}

static void render_scope_screen(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	char stats[64];
	unsigned char live = (s_scope_paused == 0U) ? 1U : 0U;
	float cur_hz, cur_db;
	unsigned char touch_in_wf = 0U;

	if ((ctx->touch != 0) && (ctx->touch->down != 0U) &&
		(PpcUi_HitTest(ctx->touch, 24, 326, 680, 244) != 0U))
	{
		touch_in_wf = 1U;
	}

	if (full_redraw != 0U)
	{
		PpcUi_FillRoundRect(ctx, 12, 64, 1000, 44, 8, PPC_COL_SURFACE);
		PpcUi_DrawRoundRect(ctx, 12, 64, 1000, 44, 8, PPC_COL_BORDER);

		if (PpcUi_Toggle(ctx, 20, 71, 86, 30, "LIVE", "HOLD", &live, PPC_COL_GREEN) != 0U)
			s_scope_paused = (live != 0U) ? 0U : 1U;
		(void)PpcUi_Toggle(ctx, 112, 71, 74, 30, "CH2", "CH2", &s_scope_ch2, PPC_COL_YELLOW);
		if (PpcUi_Button(ctx, 194, 71, 62, 30, "PID", (s_scope_mode == 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
			s_scope_mode = 0U;
		if (PpcUi_Button(ctx, 262, 71, 82, 30, "CHIRP", (s_scope_mode == 1U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
			s_scope_mode = 1U;
		if (PpcUi_Button(ctx, 350, 71, 82, 30, "RESON", (s_scope_mode == 2U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
			s_scope_mode = 2U;
		if (PpcUi_Button(ctx, 438, 71, 82, 30, "NOISE", (s_scope_mode == 3U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
			s_scope_mode = 3U;

		PpcUi_Card(ctx, 12, 114, 1000, 166, "OSCILLOSCOPE (100 HZ, 256 SAMPLES)");
		PpcUi_Card(ctx, 12, 286, 704, 304, "256-PT FFT & WATERFALL (TAP CURSOR)");
	}
	else
	{
		PpcUi_FillRect(ctx, 536, 70, 466, 30, PPC_COL_SURFACE);
		PpcHalDisp_AddDirtyRect(536, 70, 466, 30);
		PpcHalDisp_AddDirtyRect(26, 152, 972, 118);
	}

	PpcUi_Scope(ctx, 26, 152, 972, 118, s_buf_ch1, s_buf_ch2, BUF_LEN, s_buf_head,
		0.0f, 3000.0f, 0.0f, 120.0f, PPC_COL_CYAN, PPC_COL_YELLOW, s_scope_ch2, "CH1 RPM", "CH2 C");

	if ((full_redraw != 0U) || (s_fft_updated != 0U) || (touch_in_wf != 0U))
	{
		PpcUi_RenderFftWaterfall(ctx, 24, 326, 680, 104, 134, &s_cursor_bin, full_redraw);
		PpcAiDiag_RenderPanel(ctx, 724, 286, 288, 304, full_redraw);
		if (full_redraw == 0U)
		{
			PpcHalDisp_AddDirtyRect(24, 326, 680, 244);
		}
		s_fft_updated = 0U;
	}

	cur_hz = ((float)s_cursor_bin * PPC_FFT_FS_HZ) / (float)PPC_FFT_N;
	cur_db = PpcDspFft_GetBinDb(s_cursor_bin);
	snprintf(stats, sizeof(stats), "PK %.1fHz %.0fdB  C %.1fHz %.0fdB",
		PpcDspFft_GetPeakHz(), PpcDspFft_GetPeakDb(), cur_hz, cur_db);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 540, 79, stats, 2UL, PPC_COL_CYAN);
}

static void render_doom_wait_screen(ppc_ui_ctx_t *ctx)
{
	char line[96];
	PpcUi_Card(ctx, 220, 170, 584, 240, "DOOM ENGINE");
	snprintf(line, sizeof(line), "STATUS: %s", (const char *)gDoom.RuntimeStatusText);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 236, 232, 552, 28, line, 2UL, PPC_COL_CYAN);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 236, 276, 552, 28,
		"WAD: USER/Doom/doom1.wad", 2UL, PPC_COL_MUTED);
	snprintf(line, sizeof(line), "PRELOAD: %lu / %lu B",
		gDoom.WadPreloadBytes, gDoom.WadFileLength);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, 236, 320, 552, 28, line, 2UL, PPC_COL_ORANGE);
	if (PpcUi_Button(ctx, 392, 354, 240, 40, "BACK TO MONITOR", PPC_COL_ORANGE) != 0U)
	{
		s_active_screen = PPC_SCREEN_MONITOR;
	}
}

void PpcUiSample_Init(void)
{
	unsigned int i;

	s_active_screen = PPC_SCREEN_MONITOR;
	s_prev_screen = 255U;
	s_active_slider = 0;

	s_motor_run = 1U;
	s_cooling_on = 1U;
	s_fault_active = 0U;
	s_scope_paused = 0U;
	s_scope_ch2 = 1U;
	s_scope_mode = 1U;
	s_cursor_bin = 36U;

	s_target_rpm = 1800.0f;
	s_actual_rpm = 1200.0f;
	s_rpm_vel = 0.0f;
	s_temp_c = 38.0f;
	s_pid_kp = 2.4f;
	s_load_pct = 38.0f;

	s_tick = 0UL;
	s_sim_phase = 0UL;
	s_chirp_rad = 0.0f;
	s_chirp_sweep = 0.0f;
	s_frame_counter = 0UL;
	s_fps_window_ms = 0UL;
	s_fps_frames = 0UL;
	s_fps = 0U;
	s_last_frame_us = 0UL;
	s_doom_prev_wait_ms = 0UL;
	s_frame_accum = 0U;
	s_breather_skip = 0U;
	s_full_redraw = 1U;
	s_fft_updated = 1U;
	s_prev_direct_fb = 255U;
	s_buf_head = 0U;
	s_trend_head = 0U;

	gPpcUi.RequestScreen = 255U;
	gPpcUi.BackBufferAddr = 0UL;
	gPpcUi.VcHandle = 0UL;
	gPpcUi.HwFbAddr = 0UL;

	for (i = 0U; i < TREND_LEN; i++)
	{
		s_trend_rpm[i] = 1200.0f;
		s_trend_temp[i] = 38.0f;
	}

	PpcDspFft_Init();
	PpcAiDiag_Init();
	PpcAppTwin3D_Init();
	PpcAppCtrlLab_Init();
	PpcAppFluid_Init();
	PpcAppRay_Init();
	PpcAppLinux_Init();
	PpcAppDos_Init();

	for (i = 0U; i < BUF_LEN; i++)
	{
		float s1, s2;
		s_sim_phase++;
		eval_signal_sample(&s1, &s2);
		s_buf_ch1[i] = s1;
		s_buf_ch2[i] = s2;
	}
	s_buf_head = 0U;
	for (i = 0U; i < PPC_WF_ROWS; i++)
	{
		unsigned int k;
		for (k = 0U; k < 4U; k++)
		{
			float s1, s2;
			s_sim_phase++;
			eval_signal_sample(&s1, &s2);
			s_buf_ch1[s_buf_head] = s1;
			s_buf_ch2[s_buf_head] = s2;
			s_buf_head = (s_buf_head + 1U) & (BUF_LEN - 1U);
		}
		PpcDspFft_ComputeAndPush(s_buf_ch1, s_buf_head, 1200.0f, 1U);
	}
	PpcAiDiag_Infer(PpcDspFft_GetMagDb(), PpcDspFft_GetPeakHz());

	PpcHalDisp_Init();
	PpcHalTouch_Init();
	PpcWebMirror_Init();
	DoomPort_Init();
	gPpcUi.BackBufferAddr = (unsigned long)PpcHalDisp_GetBackBuffer();
}

unsigned short PpcUiSample_GetActiveScreen(void)
{
	return s_active_screen;
}

void PpcUiSample_RequestScreen(unsigned short screen)
{
	if (screen < PPC_SCREEN_COUNT)
	{
		s_active_screen = screen;
	}
}

void PpcUiSample_Cyclic(void)
{
	unsigned long *fb;
	unsigned long t0_us;
	unsigned long now_ms;
	unsigned short requested = s_active_screen;
	unsigned char do_full;
	unsigned char web_active;
	ppc_ui_ctx_t ctx;
	const ppc_touch_state_t *touch;

	s_tick++;
	step_simulation();
	PpcAppTwin3D_Step(0.01f);
	PpcAppCtrlLab_Step(0.01f);
	if (s_active_screen == PPC_SCREEN_FLUID)
	{
		PpcAppFluid_Step(0.03f);
	}
	else if (s_active_screen == PPC_SCREEN_RAY)
	{
		PpcAppRay_Step(0.03f);
	}
	PpcAppLinux_Step((s_active_screen == PPC_SCREEN_LINUX) ? 1U : 0U);
	PpcAppDos_Step((s_active_screen == PPC_SCREEN_DOS) ? 1U : 0U);

	/* Wait 2.5 s after boot for VCVisu, vcpdvnc, and ulVisapiCS initialization */
	if ((PpcHalDisp_IsArsim() == 0U) && (s_tick < 250UL))
	{
		return;
	}

	PpcWebMirror_Cyclic();
	web_active = PpcWebMirror_IsClientActive();
	gPpcUi.WebActive = web_active ? 1 : 0;
	gPpcUi.WebFrames = PpcWebMirror_GetFrameCount();
	gPpcUi.BackBufferAddr = (unsigned long)PpcHalDisp_GetBackBuffer();
	gPpcUi.VcHandle = PpcHalDisp_GetVcHandle();
	gPpcUi.HwFbAddr = PpcHalDisp_GetHwFbAddr();

	if (gPpcUi.RequestScreen < PPC_SCREEN_COUNT)
	{
		s_active_screen = gPpcUi.RequestScreen;
		gPpcUi.RequestScreen = 255U;
	}

	PpcHalTouch_Poll();
	touch = PpcHalTouch_GetState();

	if (touch->down == 0U)
	{
		s_active_slider = 0;
	}

	if (s_active_screen != s_prev_screen)
	{
		s_prev_screen = s_active_screen;
		s_active_slider = 0;
		s_full_redraw = 1U;
		s_fft_updated = 1U;
		PpcHalTouch_ResetEdges();
		PpcHalDisp_InvalidateDirty();
		if (s_active_screen == PPC_SCREEN_DOOM)
		{
			DoomDisplay_RequestFullRefresh();
		}
	}

	if (s_active_screen == PPC_SCREEN_DOOM)
	{
		DoomPort_Cyclic();
		if (DoomWadPreload_IsDone() == 0U)
		{
			now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
			if ((now_ms - s_doom_prev_wait_ms) >= 100UL)
			{
				s_doom_prev_wait_ms = now_ms;
				fb = PpcHalDisp_GetBackBuffer();
				PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
				PpcUi_Clear(&ctx, PPC_COL_BG);
				requested = PpcUi_NavBar(&ctx, s_active_screen, gDoom.Fps,
					PpcHalDisp_IsDirectFbActive(), PpcHalDisp_GetLastDirtyPct(), web_active);
				render_doom_wait_screen(&ctx);
				(void)PpcHalDisp_PresentFull();
				if (requested != s_active_screen) s_active_screen = requested;
			}
			else if (touch->just_pressed != 0U)
			{
				fb = PpcHalDisp_GetBackBuffer();
				PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
				requested = PpcUi_NavBar(&ctx, s_active_screen, gDoom.Fps,
					PpcHalDisp_IsDirectFbActive(), PpcHalDisp_GetLastDirtyPct(), web_active);
				if (requested != s_active_screen) s_active_screen = requested;
			}
		}
		gPpcUi.ActiveScreen = s_active_screen;
		gPpcUi.Fps = gDoom.Fps;
		gPpcUi.DirectFbActive = gDoom.DirectFbActive;
		gPpcUi.FrameCounter = gDoom.FrameCounter;
		return;
	}

	if (s_active_screen == PPC_SCREEN_QUAKE)
	{
		/* PrgQuake owns the LCD while ActiveScreen == PPC_SCREEN_QUAKE */
		gPpcUi.ActiveScreen = s_active_screen;
		gPpcUi.Fps = gQuake.Fps;
		gPpcUi.DirectFbActive = gQuake.DirectFbActive;
		gPpcUi.FrameCounter = gQuake.FrameCounter;
		return;
	}

	if (PpcHalDisp_IsArsim() == 0U)
	{
		if ((s_breather_skip != 0U) && (touch->just_pressed == 0U))
		{
			s_breather_skip = 0U;
			return;
		}
		s_frame_accum += 30U;
		if ((s_frame_accum < 50U) && (touch->just_pressed == 0U))
		{
			return;
		}
		if (s_frame_accum >= 50U) s_frame_accum -= 50U;
	}

	if ((touch->just_pressed != 0U) || (touch->just_released != 0U) ||
		(s_active_slider != 0) || (PpcHalDisp_WasVncJustConnected() != 0U) ||
		(PpcHalDisp_IsDirectFbActive() != s_prev_direct_fb))
	{
		s_full_redraw = 1U;
	}

	if ((s_active_screen == PPC_SCREEN_DOS) && (PpcAppDos_NeedsFullRedraw() != 0U))
	{
		s_full_redraw = 1U;
	}

	do_full = s_full_redraw;
	s_full_redraw = 0U;

	t0_us = PpcHalTouch_GetTicksUs();
	fb = PpcHalDisp_GetBackBuffer();
	PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
	ctx.active_id = s_active_slider;

	PpcHalDisp_BeginFrame();
	if (do_full != 0U)
	{
		PpcUi_Clear(&ctx, PPC_COL_BG);
		PpcHalDisp_InvalidateDirty();
		s_prev_direct_fb = PpcHalDisp_IsDirectFbActive();
		requested = PpcUi_NavBar(&ctx, s_active_screen, s_fps,
			s_prev_direct_fb, PpcHalDisp_GetLastDirtyPct(), web_active);
	}
	else
	{
		PpcUi_NavBarUpdateStats(&ctx, s_fps, PpcHalDisp_GetLastDirtyPct(), web_active);
	}

	switch (s_active_screen)
	{
		case PPC_SCREEN_MONITOR:
			render_monitor_screen(&ctx, do_full);
			break;
		case PPC_SCREEN_SCOPE:
			render_scope_screen(&ctx, do_full);
			break;
		case PPC_SCREEN_TWIN3D:
			PpcAppTwin3D_Render(&ctx, do_full);
			break;
		case PPC_SCREEN_CTRL:
			PpcAppCtrlLab_Render(&ctx, do_full);
			break;
		case PPC_SCREEN_FLUID:
			PpcAppFluid_Render(&ctx, do_full);
			break;
		case PPC_SCREEN_RAY:
			PpcAppRay_Render(&ctx, do_full);
			break;
		case PPC_SCREEN_LINUX:
			PpcAppLinux_Render(&ctx, do_full);
			break;
		case PPC_SCREEN_DOS:
			PpcAppDos_Render(&ctx, do_full);
			break;
		default:
			render_monitor_screen(&ctx, do_full);
			break;
	}
	s_active_slider = ctx.active_id;

	(void)PpcHalDisp_PresentDirty();
	s_last_frame_us = PpcHalTouch_GetTicksUs() - t0_us;
	if (s_last_frame_us >= 24000UL)
	{
		s_breather_skip = 1U;
	}

	s_frame_counter++;
	s_fps_frames++;
	now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
	if (s_fps_window_ms == 0UL)
	{
		s_fps_window_ms = now_ms;
	}
	else if ((now_ms - s_fps_window_ms) >= 1000UL)
	{
		unsigned long el = now_ms - s_fps_window_ms;
		s_fps = (unsigned short)(((s_fps_frames * 1000UL) + (el / 2UL)) / el);
		s_fps_frames = 0UL;
		s_fps_window_ms = now_ms;
	}

	if (requested != s_active_screen)
	{
		s_active_screen = requested;
		s_full_redraw = 1U;
	}

	gPpcUi.ActiveScreen = s_active_screen;
	gPpcUi.Fps = s_fps;
	gPpcUi.FrameUs = s_last_frame_us;
	gPpcUi.BlitUs = PpcHalDisp_GetLastBlitUs();
	gPpcUi.FrameCounter = s_frame_counter;
	gPpcUi.DirectFbActive = PpcHalDisp_IsDirectFbActive() ? 1 : 0;
	gPpcUi.MotorRun = s_motor_run ? 1 : 0;
	gPpcUi.CoolingOn = s_cooling_on ? 1 : 0;
	gPpcUi.FaultActive = s_fault_active ? 1 : 0;
	gPpcUi.ScopePaused = s_scope_paused ? 1 : 0;
	gPpcUi.ScopeSignalMode = s_scope_mode;
	gPpcUi.TargetRpm = s_target_rpm;
	gPpcUi.ActualRpm = s_actual_rpm;
	gPpcUi.TempC = s_temp_c;
	gPpcUi.PidKp = s_pid_kp;
	gPpcUi.LoadPct = s_load_pct;
	gPpcUi.DirtyPct = PpcHalDisp_GetLastDirtyPct();
	gPpcUi.ScopePeakHz = PpcDspFft_GetPeakHz();
	gPpcUi.ScopePeakDb = PpcDspFft_GetPeakDb();
	gPpcUi.ScopeCursorHz = ((float)s_cursor_bin * PPC_FFT_FS_HZ) / (float)PPC_FFT_N;
	gPpcUi.AiClass = (unsigned short)PpcAiDiag_GetClass();
	gPpcUi.AiAnomalyPct = (unsigned short)PpcAiDiag_GetAnomalyPct();
	gPpcUi.AiConfPct = (unsigned short)(PpcAiDiag_GetProb(PpcAiDiag_GetClass()) * 100.0f + 0.5f);
	PpcAppTwin3D_PublishTelemetry();
	PpcAppCtrlLab_PublishTelemetry();
	PpcAppFluid_PublishTelemetry();
	PpcAppRay_PublishTelemetry();
	PpcAppLinux_PublishTelemetry();
	PpcAppDos_PublishTelemetry();
}

void PpcUiSample_Exit(void)
{
	PpcWebMirror_Exit();
	PpcAppLinux_Exit();
	PpcAppDos_Exit();
	DoomPort_Exit();
	PpcHalDisp_Exit();
}
