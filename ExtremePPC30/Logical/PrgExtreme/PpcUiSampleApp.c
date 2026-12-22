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
#include "PpcUiSampleApp.h"
#include "DoomGenericBr.h"
#include "DoomDisplay4PPC30.h"

enum
{
	BUF_LEN = 160U,
	DFT_BINS = 16U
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
static unsigned short s_scope_mode = 0U; /* 0=PID, 1=CHIRP, 2=NOISE */

static float s_target_rpm = 1800.0f;
static float s_actual_rpm = 0.0f;
static float s_rpm_vel = 0.0f;
static float s_temp_c = 28.0f;
static float s_pid_kp = 2.4f;
static float s_load_pct = 38.0f;

static float s_buf_ch1[BUF_LEN];
static float s_buf_ch2[BUF_LEN];
static unsigned int s_buf_head = 0U;
static unsigned char s_spec_bins[DFT_BINS];
static unsigned char s_spec_peaks[DFT_BINS];

static unsigned long s_tick = 0UL;
static unsigned long s_sim_phase = 0UL;
static unsigned int s_chirp_ph = 0U;
static unsigned long s_lfsr = 0xACE1CAFEUL;
static unsigned long s_frame_counter = 0UL;
static unsigned long s_fps_window_ms = 0UL;
static unsigned long s_fps_frames = 0UL;
static unsigned short s_fps = 0U;
static unsigned long s_last_frame_us = 0UL;
static unsigned long s_doom_prev_wait_ms = 0UL;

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

static void step_simulation(void)
{
	const float dt = 0.01f;
	float setp = (s_motor_run != 0U && s_fault_active == 0U) ? s_target_rpm : 0.0f;
	float err = setp - s_actual_rpm;
	float load_drag = s_load_pct * 12.0f;
	float accel = (err * s_pid_kp * 6.0f) - (s_rpm_vel * 3.8f) - ((s_actual_rpm > 10.0f) ? load_drag : 0.0f);
	float heat_in;
	float cool_out;
	float sig1;
	float sig2;

	s_sim_phase++;
	s_rpm_vel += accel * dt;
	s_actual_rpm += s_rpm_vel * dt;
	if (s_actual_rpm < 0.0f)
	{
		s_actual_rpm = 0.0f;
		s_rpm_vel = 0.0f;
	}
	if (s_actual_rpm > 3000.0f)
	{
		s_actual_rpm = 3000.0f;
		s_rpm_vel = 0.0f;
	}

	heat_in = 24.0f + (s_actual_rpm * 0.022f) + (s_load_pct * 0.35f) + (s_fault_active ? 28.0f : 0.0f);
	cool_out = (s_cooling_on != 0U) ? ((s_temp_c - 22.0f) * 0.25f) : ((s_temp_c - 22.0f) * 0.06f);
	s_temp_c += (heat_in - 24.0f) * 0.008f - cool_out * 0.05f;
	if (s_temp_c < 20.0f) s_temp_c = 20.0f;
	if (s_temp_c > 120.0f) s_temp_c = 120.0f;

	/* Record every 2nd tick (50 Hz waveform capture) */
	if ((s_scope_paused == 0U) && ((s_tick & 1UL) == 0UL))
	{
		if (s_scope_mode == 0U)
		{
			sig1 = s_actual_rpm + (float)(((signed long)(next_rand() % 41UL)) - 20);
			sig2 = s_temp_c;
		}
		else if (s_scope_mode == 1U)
		{
			unsigned int step = 4U + (unsigned int)((s_sim_phase >> 6) & 7U);
			float s;
			float c;
			s_chirp_ph = (s_chirp_ph + step) & 255U;
			s = (float)PpcUi_SinQ14(s_chirp_ph) / 16384.0f;
			c = (float)PpcUi_CosQ14(s_chirp_ph) / 16384.0f;
			sig1 = 1500.0f + (s * 1200.0f * (0.35f + (s_load_pct * 0.0065f)));
			sig2 = 60.0f + (c * 42.0f);
		}
		else
		{
			float s = (float)PpcUi_SinQ14((unsigned int)(s_sim_phase * 5U)) / 16384.0f;
			float n1 = (float)(((signed long)(next_rand() % 1001UL)) - 500) * 1.4f;
			float n2 = (float)(((signed long)(next_rand() % 1001UL)) - 500) * 0.06f;
			sig1 = 1500.0f + (s * 700.0f) + n1;
			sig2 = 60.0f + n2 + ((float)PpcUi_CosQ14((unsigned int)(s_sim_phase * 9U)) / 16384.0f) * 20.0f;
		}

		if (sig1 < 0.0f) sig1 = 0.0f;
		if (sig1 > 3000.0f) sig1 = 3000.0f;
		if (sig2 < 0.0f) sig2 = 0.0f;
		if (sig2 > 120.0f) sig2 = 120.0f;

		s_buf_ch1[s_buf_head] = sig1;
		s_buf_ch2[s_buf_head] = sig2;
		s_buf_head = (s_buf_head + 1U) % BUF_LEN;
	}

	/* Compute 16-bin integer DFT over recent 32 samples every 4 ticks */
	if ((s_scope_paused == 0U) && ((s_tick & 3UL) == 0UL))
	{
		unsigned int k;
		for (k = 0U; k < DFT_BINS; k++)
		{
			signed long re = 0;
			signed long im = 0;
			unsigned int n;
			unsigned int freq = k + 1U;
			for (n = 0U; n < 32U; n++)
			{
				unsigned int idx = (s_buf_head + BUF_LEN - 32U + n) % BUF_LEN;
				signed long sample = (signed long)(s_buf_ch1[idx] - 1500.0f);
				unsigned int ang = ((n * freq * 8U) & 255U);
				re += (sample * (signed long)PpcUi_CosQ14(ang)) >> 14;
				im -= (sample * (signed long)PpcUi_SinQ14(ang)) >> 14;
			}
			{
				unsigned long mag_sq = (unsigned long)((re * re) + (im * im));
				unsigned long scaled = mag_sq >> 16;
				unsigned int val;
				if (k == 0U) scaled >>= 2;
				val = (scaled > 100UL) ? 100U : (unsigned int)scaled;
				/* Smooth bars lightly and decay peak hold */
				s_spec_bins[k] = (unsigned char)(((unsigned int)s_spec_bins[k] + val) / 2U);
				if (s_spec_bins[k] >= s_spec_peaks[k])
				{
					s_spec_peaks[k] = s_spec_bins[k];
				}
				else if (s_spec_peaks[k] > 0U)
				{
					s_spec_peaks[k]--;
				}
			}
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

static void render_monitor_screen(ppc_ui_ctx_t *ctx)
{
	char b1[32];
	char b2[32];
	char b3[32];
	unsigned long temp_col;

	/* Left column: 2 Arc Gauges */
	PpcUi_Card(ctx, 12, 68, 332, 248, "SPINDLE SPEED");
	snprintf(b1, sizeof(b1), "%d", (int)(s_actual_rpm + 0.5f));
	PpcUi_ArcGauge(ctx, 178, 206, 78, 16, s_actual_rpm, 0.0f, 3000.0f, s_target_rpm,
		(s_fault_active != 0U) ? PPC_COL_RED : PPC_COL_CYAN, b1, "RPM");

	PpcUi_Card(ctx, 12, 328, 332, 260, "THERMAL ZONE");
	temp_col = (s_temp_c >= 90.0f) ? PPC_COL_RED : ((s_temp_c >= 70.0f) ? PPC_COL_YELLOW : PPC_COL_GREEN);
	snprintf(b2, sizeof(b2), "%.1f", s_temp_c);
	PpcUi_ArcGauge(ctx, 178, 466, 78, 16, s_temp_c, 0.0f, 120.0f, 85.0f, temp_col, b2, "C");

	/* Center column: Trend + Sliders */
	PpcUi_Card(ctx, 356, 68, 348, 248, "LIVE TREND");
	PpcUi_Scope(ctx, 370, 112, 320, 190, s_buf_ch1, s_buf_ch2, BUF_LEN, s_buf_head,
		0.0f, 3000.0f, 0.0f, 120.0f, PPC_COL_CYAN, PPC_COL_YELLOW, 1U, "RPM", "TEMP");

	PpcUi_Card(ctx, 356, 328, 348, 260, "SETPOINTS");
	snprintf(b1, sizeof(b1), "%d RPM", (int)(s_target_rpm + 0.5f));
	(void)PpcUi_Slider(ctx, 1, 372, 376, 316, 56, "TARGET", &s_target_rpm, 0.0f, 3000.0f, b1, PPC_COL_CYAN);
	snprintf(b2, sizeof(b2), "%.1f", s_pid_kp);
	(void)PpcUi_Slider(ctx, 2, 372, 444, 316, 56, "PID KP", &s_pid_kp, 0.2f, 5.0f, b2, PPC_COL_ORANGE);
	snprintf(b3, sizeof(b3), "%d %%", (int)(s_load_pct + 0.5f));
	(void)PpcUi_Slider(ctx, 3, 372, 512, 316, 56, "LOAD", &s_load_pct, 0.0f, 100.0f, b3, PPC_COL_YELLOW);

	/* Right column: Control + System */
	PpcUi_Card(ctx, 716, 68, 296, 268, "CONTROL");
	(void)PpcUi_Toggle(ctx, 732, 110, 264, 52, "MOTOR: RUN", "MOTOR: STOP", &s_motor_run, PPC_COL_GREEN);
	(void)PpcUi_Toggle(ctx, 732, 172, 264, 48, "COOL: ON", "COOL: OFF", &s_cooling_on, PPC_COL_CYAN);
	if (PpcUi_Button(ctx, 732, 230, 128, 46, "FAULT", PPC_COL_RED) != 0U)
	{
		s_fault_active = 1U;
	}
	if (PpcUi_Button(ctx, 868, 230, 128, 46, "RESET", PPC_COL_ORANGE) != 0U)
	{
		s_fault_active = 0U;
	}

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
	draw_kv_row(ctx, 732, 394, 264, "FB",
		PpcHalDisp_IsDirectFbActive() ? "DIRECT HW" : "VISAPI",
		PpcHalDisp_IsDirectFbActive() ? PPC_COL_GREEN : PPC_COL_YELLOW);
	draw_kv_row(ctx, 732, 424, 264, "RES", "1024x600", PPC_COL_TEXT);
	snprintf(b1, sizeof(b1), "%lu.%lu ms",
		PpcHalDisp_GetLastBlitUs() / 1000UL,
		(PpcHalDisp_GetLastBlitUs() % 1000UL) / 100UL);
	draw_kv_row(ctx, 732, 454, 264, "BLIT", b1, PPC_COL_CYAN);
	snprintf(b2, sizeof(b2), "#%lu", s_frame_counter);
	draw_kv_row(ctx, 732, 484, 264, "FRAME", b2, PPC_COL_TEXT);
	if ((ctx->touch != 0) && (ctx->touch->down != 0U))
	{
		snprintf(b3, sizeof(b3), "%d,%d", (int)ctx->touch->x, (int)ctx->touch->y);
		draw_kv_row(ctx, 732, 514, 264, "TOUCH", b3, PPC_COL_ORANGE);
	}
	else
	{
		draw_kv_row(ctx, 732, 514, 264, "TOUCH", "IDLE", PPC_COL_MUTED);
	}
	draw_kv_row(ctx, 732, 544, 264, "CPU",
		PpcHalDisp_IsArsim() ? "ARSIM" : "AM335x", PPC_COL_ORANGE);
}

static void render_scope_screen(ppc_ui_ctx_t *ctx)
{
	char stats[48];
	unsigned char live = (s_scope_paused == 0U) ? 1U : 0U;

	/* Toolbar */
	PpcUi_FillRoundRect(ctx, 12, 68, 1000, 50, 8, PPC_COL_SURFACE);
	PpcUi_DrawRoundRect(ctx, 12, 68, 1000, 50, 8, PPC_COL_BORDER);

	if (PpcUi_Toggle(ctx, 24, 76, 108, 34, "LIVE", "HOLD", &live, PPC_COL_GREEN) != 0U)
	{
		s_scope_paused = (live != 0U) ? 0U : 1U;
	}
	(void)PpcUi_Toggle(ctx, 140, 76, 116, 34, "CH2 ON", "CH2 OFF", &s_scope_ch2, PPC_COL_YELLOW);

	if (PpcUi_Button(ctx, 272, 76, 86, 34, "PID",
		(s_scope_mode == 0U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
	{
		s_scope_mode = 0U;
	}
	if (PpcUi_Button(ctx, 366, 76, 98, 34, "CHIRP",
		(s_scope_mode == 1U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
	{
		s_scope_mode = 1U;
	}
	if (PpcUi_Button(ctx, 472, 76, 98, 34, "NOISE",
		(s_scope_mode == 2U) ? PPC_COL_ORANGE : PPC_COL_BORDER_HI) != 0U)
	{
		s_scope_mode = 2U;
	}

	snprintf(stats, sizeof(stats), "CH1 %d  CH2 %.1f",
		(int)(s_buf_ch1[(s_buf_head + BUF_LEN - 1U) % BUF_LEN] + 0.5f),
		s_buf_ch2[(s_buf_head + BUF_LEN - 1U) % BUF_LEN]);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, 660, 86, stats, 2UL, PPC_COL_CYAN);

	PpcUi_Card(ctx, 12, 128, 1000, 250, "OSCILLOSCOPE");
	PpcUi_Scope(ctx, 28, 170, 968, 194, s_buf_ch1, s_buf_ch2, BUF_LEN, s_buf_head,
		0.0f, 3000.0f, 0.0f, 120.0f, PPC_COL_CYAN, PPC_COL_YELLOW, s_scope_ch2, "CH1 RPM", "CH2 C");

	PpcUi_Card(ctx, 12, 388, 1000, 200, "SPECTRUM (16-BIN DFT)");
	PpcUi_Spectrum(ctx, 28, 430, 968, 144, s_spec_bins, s_spec_peaks, DFT_BINS,
		PPC_COL_CYAN, PPC_COL_YELLOW);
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
	s_scope_mode = 0U;

	s_target_rpm = 1800.0f;
	s_actual_rpm = 1200.0f;
	s_rpm_vel = 0.0f;
	s_temp_c = 38.0f;
	s_pid_kp = 2.4f;
	s_load_pct = 38.0f;

	for (i = 0U; i < BUF_LEN; i++)
	{
		s_buf_ch1[i] = 1200.0f;
		s_buf_ch2[i] = 38.0f;
	}
	memset(s_spec_bins, 0, sizeof(s_spec_bins));
	memset(s_spec_peaks, 0, sizeof(s_spec_peaks));
	s_buf_head = 0U;

	s_tick = 0UL;
	s_sim_phase = 0UL;
	s_frame_counter = 0UL;
	s_fps_window_ms = 0UL;
	s_fps_frames = 0UL;
	s_fps = 0U;
	s_last_frame_us = 0UL;
	s_doom_prev_wait_ms = 0UL;

	PpcHalDisp_Init();
	PpcHalTouch_Init();
	DoomPort_Init();
}

unsigned short PpcUiSample_GetActiveScreen(void)
{
	return s_active_screen;
}

void PpcUiSample_RequestScreen(unsigned short screen)
{
	if (screen <= PPC_SCREEN_DOOM)
	{
		s_active_screen = screen;
	}
}

void PpcUiSample_Cyclic(void)
{
	unsigned long *fb;
	unsigned long t0_us;
	unsigned long now_ms;
	unsigned short requested;
	ppc_ui_ctx_t ctx;
	const ppc_touch_state_t *touch;

	s_tick++;
	step_simulation();
	/* Wait 2.5 s after boot for VCVisu, vcpdvnc, and ulVisapiCS initialization */
	if ((PpcHalDisp_IsArsim() == 0U) && (s_tick < 250UL))
	{
		return;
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
		PpcHalTouch_ResetEdges();
		if (s_active_screen == PPC_SCREEN_DOOM)
		{
			/* Force DOOM display to paint a full frame on re-entry */
			DoomDisplay_RequestFullRefresh();
		}
	}

	if (s_active_screen == PPC_SCREEN_DOOM)
	{
		DoomPort_Cyclic();
		/* While WAD is still loading or missing, keep the nav bar usable */
		if (DoomWadPreload_IsDone() == 0U)
		{
			now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
			if ((now_ms - s_doom_prev_wait_ms) >= 100UL)
			{
				s_doom_prev_wait_ms = now_ms;
				fb = PpcHalDisp_GetBackBuffer();
				PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
				PpcUi_Clear(&ctx, PPC_COL_BG);
				requested = PpcUi_NavBar(&ctx, s_active_screen, gDoom.Fps, PpcHalDisp_IsDirectFbActive());
				render_doom_wait_screen(&ctx);
				(void)PpcHalDisp_PresentFull();
				if (requested != s_active_screen)
				{
					s_active_screen = requested;
				}
			}
			else if (touch->just_pressed != 0U)
			{
				fb = PpcHalDisp_GetBackBuffer();
				PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
				requested = PpcUi_NavBar(&ctx, s_active_screen, gDoom.Fps, PpcHalDisp_IsDirectFbActive());
				if (requested != s_active_screen)
				{
					s_active_screen = requested;
				}
			}
		}
		gPpcUi.ActiveScreen = s_active_screen;
		gPpcUi.Fps = gDoom.Fps;
		gPpcUi.DirectFbActive = gDoom.DirectFbActive;
		gPpcUi.FrameCounter = gDoom.FrameCounter;
		return;
	}

	/* Pace HMI screens cleanly at ~50 FPS (every 2nd 10 ms tick on hardware, every tick on ARsim) */
	if ((PpcHalDisp_IsArsim() == 0U) && ((s_tick & 1UL) != 0UL) &&
		(touch->just_pressed == 0U))
	{
		return;
	}

	t0_us = PpcHalTouch_GetTicksUs();
	fb = PpcHalDisp_GetBackBuffer();
	PpcUi_InitContext(&ctx, fb, PPC_LCD_W, PPC_LCD_H, touch);
	ctx.active_id = s_active_slider;

	PpcUi_Clear(&ctx, PPC_COL_BG);
	requested = PpcUi_NavBar(&ctx, s_active_screen, s_fps, PpcHalDisp_IsDirectFbActive());
	if (s_active_screen == PPC_SCREEN_MONITOR)
	{
		render_monitor_screen(&ctx);
	}
	else
	{
		render_scope_screen(&ctx);
	}
	s_active_slider = ctx.active_id;

	(void)PpcHalDisp_PresentFull();
	s_last_frame_us = PpcHalTouch_GetTicksUs() - t0_us;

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
}

void PpcUiSample_Exit(void)
{
	DoomPort_Exit();
	PpcHalDisp_Exit();
}
